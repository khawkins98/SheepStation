"""Offline tests for run_uidump_live_items's pre-cleanup diagnostic capture.

Human guidance: on a journey TimeoutError/AcceptanceError, capture an independent VNC screenshot,
the frontApp/modal sampler, the UIDUMP handshake files, and a bounded boot-log tail BEFORE this
run's own cleanup tears the emulator down -- since exactly this class of failure means UIDUMP
itself was starved, an independent VNC capture is the only way to see what was actually on screen.
The capture must never suppress cleanup, must be bounded, and unavailable pieces must be
annotated rather than silently dropped.
"""
import sys

import pytest

import run_native_atapi_install
import run_siliconsheep_install as installer
import run_uidump_live_items


def _patch_slots_root(monkeypatch, slots_dir):
    """Redirect `_find_lease_for_dump_dir`'s hardcoded "/tmp/ss-slots" scan to a temp dir, without
    touching the real slot tree (which may hold other agents'/the user's live leases)."""
    import pathlib
    real_path_cls = pathlib.Path

    def fake_path(arg, *rest):
        if arg == "/tmp/ss-slots":
            return slots_dir
        return real_path_cls(arg, *rest)

    monkeypatch.setattr(run_uidump_live_items, "Path", fake_path)


def test_find_lease_for_dump_dir_matches_on_ns_ui_dump_dir(tmp_path, monkeypatch):
    slots = tmp_path / "ss-slots"
    (slots / "slot0").mkdir(parents=True)
    (slots / "slot1").mkdir(parents=True)
    (slots / "slot0" / "lease").write_text(
        "label=other-run\nrundir=/tmp/other\nenv=NS_UI_DUMP_DIR=/tmp/other/ui FOO=1\n")
    (slots / "slot1" / "lease").write_text(
        "label=mine\nrundir=/tmp/mine\nenv=NS_UI_DUMP_DIR=/tmp/mine/ui FOO=1\n")
    _patch_slots_root(monkeypatch, slots)

    lease = run_uidump_live_items._find_lease_for_dump_dir(tmp_path.__class__("/tmp/mine/ui"))
    assert lease is not None
    assert lease["label"] == "mine"
    assert lease["rundir"] == "/tmp/mine"


def test_find_lease_for_dump_dir_returns_none_when_no_match(tmp_path, monkeypatch):
    slots = tmp_path / "ss-slots"
    (slots / "slot0").mkdir(parents=True)
    (slots / "slot0" / "lease").write_text("label=other\nenv=NS_UI_DUMP_DIR=/tmp/other/ui\n")
    _patch_slots_root(monkeypatch, slots)

    lease = run_uidump_live_items._find_lease_for_dump_dir(tmp_path.__class__("/tmp/nomatch/ui"))
    assert lease is None


def test_capture_diagnostics_annotates_missing_lease(tmp_path, monkeypatch):
    """No slot lease found at all (e.g. the run never got far enough) -> a clear annotation, not
    an exception, and no screenshot/boot-log/handshake keys fabricated."""
    monkeypatch.setattr(run_uidump_live_items, "_find_lease_for_dump_dir", lambda dump_dir: None)
    work = tmp_path / "work"
    work.mkdir()
    result = run_uidump_live_items._capture_diagnostics_before_cleanup(work, work / "diagnostics")
    assert "could not locate" in result["error"]
    assert "screenshot" not in result


def test_capture_diagnostics_annotates_unavailable_screenshot_without_raising(tmp_path, monkeypatch):
    """A lease is found but its prefs carry no vncport (or the VNC connection itself fails) ->
    annotate "unavailable", never raise, and still attempt the other pieces (boot log / handshake)."""
    work = tmp_path / "work"
    (work / "ui").mkdir(parents=True)
    (work / "ui" / "ns_ui.req").write_text("{}")
    rundir = tmp_path / "rundir"
    rundir.mkdir()
    (rundir / "prefs").write_text("rom /x\nnogui true\n")   # no vncport line
    (rundir / "boot.log").write_text("[BOOT] hello\n[APP] frontApp='Finder' modal=0\n")

    monkeypatch.setattr(run_uidump_live_items, "_find_lease_for_dump_dir",
                        lambda dump_dir: {"label": "mine", "rundir": str(rundir)})

    result = run_uidump_live_items._capture_diagnostics_before_cleanup(work, work / "diagnostics")
    assert result["screenshot"] == "unavailable (no C2.0 RPC endpoint found in run-local boot.log)"
    assert result["last_app_sample"] == "[APP] frontApp='Finder' modal=0"
    assert str(work / "diagnostics" / "ns_ui.req") in result["handshake_files_copied"]


def test_capture_diagnostics_never_raises_on_unexpected_lease_shape(tmp_path, monkeypatch):
    """A lease missing `rundir` entirely must not crash the capture -- annotate and move on."""
    monkeypatch.setattr(run_uidump_live_items, "_find_lease_for_dump_dir",
                        lambda dump_dir: {"label": "mine"})   # no "rundir" key
    work = tmp_path / "work"
    work.mkdir()
    result = run_uidump_live_items._capture_diagnostics_before_cleanup(work, work / "diagnostics")
    assert result["lease_label"] == "mine"
    assert "unavailable" in result["screenshot"]
    assert "unavailable" in result["last_app_sample"]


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


def test_diagnostics_captured_before_cleanup_on_timeout_error(monkeypatch, tmp_path):
    """Ordering guarantee: the capture must happen (and be attempted) before the cleanup
    functions run -- proven by having the capture spy assert none of the cleanup spies have
    fired yet at the moment it is called."""
    order = []

    def spy_capture(work, receipt_dir):
        order.append("capture")
        assert "cleanup" not in order
        return {"captured": True}

    monkeypatch.setattr(run_uidump_live_items, "_capture_diagnostics_before_cleanup", spy_capture)
    monkeypatch.setattr(run_native_atapi_install, "cleanup",
                        lambda: order.append("cleanup"))
    monkeypatch.setattr(installer, "cleanup_active_launches",
                        lambda: order.append("cleanup"))
    monkeypatch.setattr(installer.vnc_driver, "shutdown",
                        lambda: order.append("cleanup"))

    def raiser(argv):
        raise TimeoutError("no UI snapshot within 60.0s")

    code = _run_main_with_mocked_journey(monkeypatch, raiser, tmp_path)

    assert code == 1
    assert order[0] == "capture"
    assert order.count("cleanup") == 3


def test_cleanup_runs_even_if_diagnostic_capture_raises(monkeypatch, tmp_path, cleanup_spies):
    def broken_capture(work, receipt_dir):
        raise RuntimeError("VNC connection refused")

    monkeypatch.setattr(run_uidump_live_items, "_capture_diagnostics_before_cleanup", broken_capture)

    def raiser(argv):
        raise run_native_atapi_install.JourneyError("native installer did not reach Mac OS 9.2.2")

    code = _run_main_with_mocked_journey(monkeypatch, raiser, tmp_path)

    assert code == 1   # still a bounded FAIL, not an uncaught crash from the broken capture
    assert cleanup_spies == {"cleanup": 1, "cleanup_active_launches": 1, "vnc_shutdown": 1}


def test_cleanup_runs_even_if_diagnostic_capture_times_out(monkeypatch, tmp_path, cleanup_spies):
    """A capture step that itself blocks past its budget (simulated here as a slow function
    that we just let run to completion, since the budget is a soft per-step check, not a hard
    preemptive kill) must still be followed by cleanup."""
    def slow_capture(work, receipt_dir):
        # Simulate exceeding the soft budget without actually sleeping in the test.
        return {"screenshot": "unavailable (budget exceeded)"}

    monkeypatch.setattr(run_uidump_live_items, "_capture_diagnostics_before_cleanup", slow_capture)

    def raiser(argv):
        raise installer.siliconsheep.AcceptanceError("Setup Assistant did not appear")

    code = _run_main_with_mocked_journey(monkeypatch, raiser, tmp_path)

    assert code == 1
    assert cleanup_spies == {"cleanup": 1, "cleanup_active_launches": 1, "vnc_shutdown": 1}


def test_diagnostics_not_captured_on_success(monkeypatch, tmp_path):
    """No failure -> no diagnostic capture attempt at all (nothing went wrong to explain)."""
    calls = []
    monkeypatch.setattr(run_uidump_live_items, "_capture_diagnostics_before_cleanup",
                        lambda work, receipt_dir: calls.append(1))

    def fake_main(argv):
        return 0

    _run_main_with_mocked_journey(monkeypatch, fake_main, tmp_path)
    assert calls == []


def test_artifact_retention_is_bounded_to_named_files_only(tmp_path, monkeypatch):
    """The handshake copy step only ever copies the four named files -- proves retention is
    bounded (not e.g. an unbounded rglob of the whole dump dir, which could pick up unrelated or
    unbounded content)."""
    work = tmp_path / "work"
    ui = work / "ui"
    ui.mkdir(parents=True)
    for name in ("ns_ui.req", ".ns_ui.req.consumed", "ns_ui.A.json", "ns_ui.done", "unexpected.tmp"):
        (ui / name).write_text("x")
    rundir = tmp_path / "rundir"
    rundir.mkdir()
    (rundir / "prefs").write_text("nogui true\n")
    monkeypatch.setattr(run_uidump_live_items, "_find_lease_for_dump_dir",
                        lambda dump_dir: {"label": "mine", "rundir": str(rundir)})

    result = run_uidump_live_items._capture_diagnostics_before_cleanup(work, work / "diagnostics")
    copied_names = {p.rsplit("/", 1)[-1] for p in result["handshake_files_copied"]}
    assert copied_names == {"ns_ui.req", "ns_ui.req.consumed", "ns_ui.A.json", "ns_ui.done"}
    assert "unexpected.tmp" not in copied_names
    assert not (work / "diagnostics" / "unexpected.tmp").exists()
