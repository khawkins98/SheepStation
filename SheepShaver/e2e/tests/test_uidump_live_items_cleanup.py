"""Offline regression: run_uidump_live_items.main() must never leak a live emulator/slot lease.

#1046's first Setup Assistant attempt did exactly that: run_native_atapi_install.main() raised
JourneyError, which propagated uncaught past our own call (main() itself never catches it -- only
its `if __name__` guard does, which calling it as a library function bypasses), skipping
run_native_atapi_install.cleanup() / installer.cleanup_active_launches() /
installer.vnc_driver.shutdown() and leaving a live SheepShaver process holding a slot lease.

These tests mock run_native_atapi_install.main() itself (never launching anything real) and prove
our wrapper's own except/finally always: (a) calls all three cleanup functions exactly once,
(b) returns a bounded FAIL (exit code 1) rather than letting the exception escape, for both an
exception main() is documented to raise (JourneyError) and one of the other accepted types
(installer.siliconsheep.AcceptanceError).
"""
import sys

import pytest

import run_native_atapi_install
import run_siliconsheep_install as installer
import run_uidump_live_items


@pytest.fixture
def cleanup_spies(monkeypatch):
    calls = {"cleanup": 0, "cleanup_active_launches": 0, "vnc_shutdown": 0}
    monkeypatch.setattr(run_native_atapi_install, "cleanup",
                        lambda: calls.__setitem__("cleanup", calls["cleanup"] + 1))
    monkeypatch.setattr(installer, "cleanup_active_launches",
                        lambda: calls.__setitem__("cleanup_active_launches",
                                                  calls["cleanup_active_launches"] + 1))
    monkeypatch.setattr(installer.vnc_driver, "shutdown",
                        lambda: calls.__setitem__("vnc_shutdown", calls["vnc_shutdown"] + 1))
    return calls


def _run_main_with_mocked_journey(monkeypatch, raiser, tmp_path):
    monkeypatch.setattr(sys, "argv", ["run_uidump_live_items.py", "--work", str(tmp_path / "work")])
    monkeypatch.setattr(run_native_atapi_install, "main", raiser)
    return run_uidump_live_items.main()


def test_journey_error_is_caught_cleaned_up_and_bounded(monkeypatch, tmp_path, cleanup_spies):
    def raiser(argv):
        raise run_native_atapi_install.JourneyError("native installer did not reach Mac OS 9.2.2")

    code = _run_main_with_mocked_journey(monkeypatch, raiser, tmp_path)

    assert code == 1   # bounded FAIL, not an uncaught traceback / nonzero-by-accident
    assert cleanup_spies == {"cleanup": 1, "cleanup_active_launches": 1, "vnc_shutdown": 1}


def test_acceptance_error_is_also_caught_cleaned_up_and_bounded(monkeypatch, tmp_path, cleanup_spies):
    """AcceptanceError is the OTHER type run_native_atapi_install.py's own accepted-exception
    tuple names -- our wrapper must treat it identically to JourneyError, not just the one type
    the first failure happened to hit."""
    def raiser(argv):
        raise installer.siliconsheep.AcceptanceError("Setup Assistant did not appear")

    code = _run_main_with_mocked_journey(monkeypatch, raiser, tmp_path)

    assert code == 1
    assert cleanup_spies == {"cleanup": 1, "cleanup_active_launches": 1, "vnc_shutdown": 1}


def test_cleanup_still_runs_on_success(monkeypatch, tmp_path, cleanup_spies):
    """Cleanup must run on the ordinary success path too, not only in the exception branch."""
    def fake_main(argv):
        return 0

    code = _run_main_with_mocked_journey(monkeypatch, fake_main, tmp_path)

    # No fixture was ever captured by the (mocked, no-op) journey, so this is a bounded FAIL for a
    # DIFFERENT, already-tested reason (see run_uidump_live_items main()'s own verdict logic) --
    # what THIS test asserts is that cleanup still ran exactly once on this non-exception path.
    assert code == 1
    assert cleanup_spies == {"cleanup": 1, "cleanup_active_launches": 1, "vnc_shutdown": 1}


def test_quit_first_boot_assistant_is_restored_after_failure(monkeypatch, tmp_path, cleanup_spies):
    """The monkeypatch on installer.quit_first_boot_assistant must be undone even when the
    journey raises -- a leaked patch would corrupt every later import of this module in the same
    process (e.g. a second run in the same pytest session, or a future caller)."""
    original = installer.quit_first_boot_assistant

    def raiser(argv):
        raise run_native_atapi_install.JourneyError("boom")

    _run_main_with_mocked_journey(monkeypatch, raiser, tmp_path)

    assert installer.quit_first_boot_assistant is original
