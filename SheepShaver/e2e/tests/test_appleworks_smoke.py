import json
import os
from pathlib import Path

import pytest

from run_appleworks_smoke import (
    EXPECTED_REPLACEMENTS, SEED_KEY_DELAY_S, SEED_TEXT, _adb_key_summary,
    _record_failure_key_summary, _replacement_count, _require_no_lost_keys,
    _finder_settled, _restoration_seen)
from run_newworld_benchmark import LifecycleLeaseError, SlotRunner
from test_newworld_benchmark import action_exit_scenario, owned_slot


def test_default_document_has_deterministic_replacement_count():
    assert EXPECTED_REPLACEMENTS == 40960


def test_replacement_count_parses_observed_appleworks_result():
    assert _replacement_count("5,120 occurrence(s) replaced.") == 5120
    assert _replacement_count("5120 occurrence(s) replaced.") == 5120


def test_replacement_count_fails_closed_without_semantic_result():
    with pytest.raises(ValueError, match="lacks an occurrence count"):
        _replacement_count("The Change All feature is not undoable.")


# #2058: lost keys fail the run closed. Lines are verbatim from the 2026-10-22
# runs on main c34ebe900 (/Users/Shared/macemu/dumps/alpha-smoke-20261022/).
FAST_SUMMARY = (
    "[ADB-KEY] summary attempted=1246 enqueued=904 delivered=904 overflow=330 "
    "reset_discarded=0 pending=0 peak=63 conserve=1/1 trace_lines=64+64 reset_lost_up=0 "
    "deferred_up=391 flushed_up=379 coalesced_up=12 owed_up=0 owed_reset=0\n")
PACED_SUMMARY = (
    "[ADB-KEY] summary attempted=1244 enqueued=1244 delivered=1244 overflow=0 "
    "reset_discarded=0 pending=0 peak=13 conserve=1/1 trace_lines=64+64 reset_lost_up=0 "
    "deferred_up=0 flushed_up=0 coalesced_up=0 owed_up=0 owed_reset=0\n")


def test_seed_is_typed_at_measured_human_pace():
    assert SEED_KEY_DELAY_S >= 0.08
    assert len(SEED_TEXT) == 440
    text = Path(__import__("run_appleworks_smoke").__file__).read_text()
    assert "vnc.type_text(SEED_TEXT, delay=SEED_KEY_DELAY_S)" in text
    assert "delay=0.01" not in text


def test_key_summary_parses_last_line_and_accepts_lossless_run():
    log = "[ADB-KEY] armed max-lines=64\n" + FAST_SUMMARY + "noise\n" + PACED_SUMMARY
    summary = _adb_key_summary(log)
    assert summary["attempted"] == summary["delivered"] == 1244
    assert summary["overflow"] == 0 and summary["peak"] == 13
    _require_no_lost_keys(summary)


def test_key_overflow_fails_closed():
    with pytest.raises(RuntimeError, match="overflowed: 330 key edge"):
        _require_no_lost_keys(_adb_key_summary(FAST_SUMMARY))


def test_undelivered_keys_fail_closed_without_overflow():
    with pytest.raises(RuntimeError, match="delivered=1240 attempted=1244"):
        _require_no_lost_keys({"attempted": 1244, "delivered": 1240, "overflow": 0})


def test_missing_key_summary_is_unmeasured_not_zero():
    with pytest.raises(RuntimeError, match="UNMEASURED"):
        _adb_key_summary("[CUDA] authentic guest POWERDOWN acknowledged\n")
    with pytest.raises(RuntimeError, match="lacks overflow"):
        _require_no_lost_keys({"attempted": 3, "delivered": 3})


def test_failure_records_key_summary_beside_the_error(tmp_path, capsys):
    (tmp_path / "emulator.log").write_text(FAST_SUMMARY)
    result = {"verdict": "FAIL", "error": "count mismatch"}
    _record_failure_key_summary(tmp_path, result, "emulator.log")
    assert result["adb_key_summary"]["overflow"] == 330
    assert json.loads((tmp_path / "result.json").read_text())["adb_key_summary"]["peak"] == 63
    assert "overflow=330" in capsys.readouterr().out
    passed = {"verdict": "PASS"}
    _record_failure_key_summary(tmp_path, passed, "emulator.log")
    assert "adb_key_summary" not in passed


def test_change_all_host_sample_stops_at_semantic_boundary_and_disqualifies_timing():
    text = Path(__import__("run_appleworks_smoke").__file__).read_text()
    assert "NS_E2E_APPLEWORKS_HOST_SAMPLE_SECONDS" in text
    assert 'artifacts / "host-change-all-sample.txt"' in text
    assert "host_sample.request_boundary_stop()" in text
    assert "host_sample.finish_boundary_stop()" in text
    assert '"semantic_boundary": "change-all-result-visible"' in text
    assert "not profile_enabled and not sample_seconds" in text
    assert '"NS_JIT_NATIVE_MAP": str(native_map_path)' in text
    assert 'artifacts / "jit-change-all-native-attribution.json"' in text
    assert 'attribution["map_generation"] != result["full_cache_flushes"]' in text



def test_productivity_clone_arms_hybrid_prerequisite_without_alert_repair(
        monkeypatch, tmp_path):
    launches = []

    class InspectLaunch(SlotRunner):
        def start(self):
            launches.append(self)
            # Inspect the actual runner construction without booting a guest.
            raise RuntimeError("offline launch boundary")

        def log_text(self):
            return ""

        def slot_outcome(self):
            return None

        def terminate(self):
            pass

    code, result, _ = _run_main_with_runner(monkeypatch, tmp_path, InspectLaunch)
    runner, = launches
    assert code == 1 and result["error"] == "offline launch boundary"
    assert runner.profile == "newworld-e2e-v0228"
    assert runner.extra_env == {
        "NS_ADB_KEY_TRACE": "1",
        "NS_UI_FOREGROUND_SNAPSHOT": "1",
        "NS_CONSOLE_MANAGED": "1",
        "NS_CONSOLE_OWNER_PID": str(os.getpid()),
    }
    assert runner.media != tmp_path / "source.dsk"
    assert (tmp_path / "source.dsk").read_bytes() == b"disk"
    assert not runner.media.exists()  # only the disposable clone is removed
    assert runner.emulator_args == ("--mousebus", "adb", "--noclipboard", "true")


# --- #1880: result.json always carries a verdict, and the slot outcome when
# it is measurable.  Mirrors tests/test_photoshop_smoke.py (#1876 / PR #1877).

EXIT_70 = {"exit": 70, "timed_out": False, "relay_exit": 70, "lease_exit_status": "70"}


def _run_main_with_runner(monkeypatch, tmp_path, runner_class, env=None):
    """Drive main() with only the slot runner (and its I/O edges) substituted."""
    import run_appleworks_smoke as smoke

    source = tmp_path / "source.dsk"
    source.write_bytes(b"disk")
    artifacts = tmp_path / "artifacts"
    monkeypatch.setenv("NS_E2E_APPLEWORKS_DISK", str(source))
    monkeypatch.setenv("NS_E2E_APPLEWORKS_ARTIFACT_DIR", str(artifacts))
    for name in ("NS_E2E_APPLEWORKS_HOST_SAMPLE_SECONDS", "NS_E2E_JIT_NATIVE_MAP",
                 "NS_E2E_APPLEWORKS_PROFILE"):
        monkeypatch.delenv(name, raising=False)
    for name, value in (env or {}).items():
        monkeypatch.setenv(name, value)
    monkeypatch.setattr(smoke, "_clone_disk",
                        lambda _source, output: Path(output).write_bytes(b"clone"))
    monkeypatch.setattr(smoke, "SlotRunner", runner_class)
    code = smoke.main()
    return code, json.loads((artifacts / "result.json").read_text()), artifacts


def test_guest_exit_first_records_fail_with_slot_exit(monkeypatch, tmp_path, owned_slot):
    import run_appleworks_smoke as smoke

    runner, proc, *_ = owned_slot
    proc.stdout = iter([])
    exit_guest, _ = action_exit_scenario(owned_slot, "guest_exit")
    # main() starts the runner and binds its lease. Lose the emulated child
    # during the next action so the real guard and relay produce the receipt.
    monkeypatch.setattr(smoke, "_validate_provenance", lambda owner: owner.action(exit_guest))
    code, result, artifacts = _run_main_with_runner(
        monkeypatch, tmp_path, lambda *args, **kwargs: runner)
    assert code == 1
    assert result["verdict"] == "FAIL"
    assert result["error"] == "slot lease names an exited wrapper or emulator"
    assert result["slot_outcome"]["exit"] == 70
    assert result["slot_outcome"]["timed_out"] is False
    assert result["reason"].startswith("guest exited during the run:")
    assert result["slot_outcome"] == EXIT_70
    assert (artifacts / "emulator.log").read_text() == "owned log\n"
    # Existing fields survive unrenamed.
    assert result["workload"]["expected_replacements"] == EXPECTED_REPLACEMENTS
    assert result["host_repair_dismissed"] is False


def test_unbound_exit_message_is_inconclusive(monkeypatch, tmp_path):
    class Unbound(SlotRunner):
        def start(self):
            raise LifecycleLeaseError("slot lease names an exited wrapper or emulator")

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, Unbound)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "slot_outcome" not in result
    assert not (artifacts / "emulator.log").exists()


def test_failure_path_lease_refusal_is_inconclusive_not_traceback(monkeypatch, tmp_path):
    """#1880: the report path's own refusal is a typed verdict, never scored."""

    terminated = []

    class NeverSettles(SlotRunner):
        def start(self):
            raise RuntimeError("emulator did not reach settled Finder")

        def log_text(self):
            # Refuses on the failure-path read; a later read would succeed.
            # The post-terminate refresh must not use it to overturn the
            # INCONCLUSIVE or to publish a log.
            if not terminated:
                raise LifecycleLeaseError(
                    "slot wrapper did not exit within 30s after its emulator exited")
            return "late tail\n"

        def slot_outcome(self):
            return dict(EXIT_70)

        def terminate(self):
            terminated.append(True)

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, NeverSettles)
    assert terminated
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "did not exit within" in result["lease_refusal"]
    assert result["error"] == "emulator did not reach settled Finder"
    assert "slot_outcome" not in result
    # Nothing unowned was published as this run's log, not even by the
    # post-terminate refresh.
    assert not (artifacts / "emulator.log").exists()


def test_guest_side_failure_gains_slot_outcome_after_terminate(monkeypatch, tmp_path):
    """While the relay runs the outcome is unmeasured; after terminate it is recorded."""
    terminated = []

    class StillRunning(SlotRunner):
        def start(self):
            raise RuntimeError("AppleWorks did not launch")

        def log_text(self):
            return "tail after TERM\n" if terminated else "prefix\n"

        def slot_outcome(self):
            # None while the relay is alive: unmeasured, never inferred.
            return ({"exit": 143, "timed_out": False, "relay_exit": 143,
                     "lease_exit_status": "143"} if terminated else None)

        def terminate(self):
            terminated.append(True)

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, StillRunning)
    assert code == 1
    assert result["verdict"] == "FAIL"
    assert result["slot_outcome"]["exit"] == 143
    assert (artifacts / "emulator.log").read_text() == "tail after TERM\n"


def test_record_pass_writes_uniform_verdict_and_outcome():
    from run_appleworks_install import _record_pass

    class Runner:
        def slot_outcome(self):
            return {"exit": 0, "timed_out": False, "relay_exit": 0,
                    "lease_exit_status": "0"}

    result = {"verified": True}
    _record_pass(Runner(), result)
    assert result == {"verified": True, "verdict": "PASS", "slot_outcome": {
        "exit": 0, "timed_out": False, "relay_exit": 0, "lease_exit_status": "0"}}

    class NoOutcome(Runner):
        def slot_outcome(self):
            return None   # unmeasured: omitted, never inferred

    result = {}
    _record_pass(NoOutcome(), result)
    assert result == {"verdict": "PASS"}


def test_pass_path_records_pass_before_result_json():
    # The PASS path needs a guest; pin that it records the verdict after the
    # clean-shutdown check and immediately before its result.json write, so a
    # lease refusal while reading the outcome falls into the failure path
    # instead of a scored PASS.
    text = Path(__import__("run_appleworks_smoke").__file__).read_text()
    pass_block = text[:text.index('print(f"PASS: AppleWorks replaced')]
    record = pass_block.rindex("_record_pass(runner, result)")
    assert record > pass_block.rindex('result["clean_shutdown"] = True')
    assert record < pass_block.rindex("_write_result(stage, result)")


@pytest.mark.skipif(not __import__("run_appleworks_smoke").DEFAULT_DISK.is_file(),
                    reason="reference disk asset not staged")
def test_saved_document_reader_sees_embedded_hfsplus_and_refuses_absence():
    # #2058: the classic-HFS reader saw only the wrapper of this disk. The HFS+
    # reader must resolve the Desktop Folder file even when another folder holds
    # the same name (the Desktop alias "Adobe Photoshop 7.0"), and refuse a missing one.
    from run_appleworks_smoke import DEFAULT_DISK, _read_saved_document
    path, cnid, data, same = _read_saved_document(DEFAULT_DISK, "Adobe Photoshop 7.0")
    assert path == "/Desktop Folder/Adobe Photoshop 7.0" and cnid > 16 and data == b""
    assert same == [
        "/Applications (Mac OS 9)/Adobe Photoshop 7/Adobe Photoshop 7.0/Adobe Photoshop 7.0",
        "/Applications (Mac OS 9)/Adobe Photoshop 7/Adobe Photoshop 7.0/Contents/MacOS/Adobe Photoshop 7.0",
        "/Applications (Mac OS 9)/Adobe Photoshop 7/Adobe Photoshop 7.0/Contents/MacOSClassic/Adobe Photoshop 7.0",
        "/Desktop Folder/Adobe Photoshop 7.0",
    ]
    with pytest.raises(RuntimeError, match="found 0"):
        _read_saved_document(DEFAULT_DISK, "NSAWSmoke.cwk")
    with pytest.raises(RuntimeError, match="found 0"):
        _read_saved_document(DEFAULT_DISK, "Adobe Photoshop 7.0", folder="/Applications (Mac OS 9)")


def test_window_restoration_needs_finder_restore_after_ready():
    # Shapes are verbatim [APP]/[READY] lines from run 6 (2026-10-22).
    ready = "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=2343 (39.0s)\n"
    restored = ("[APP] frontApp='Finder' modal=0 win=0xb1f5b0 title='AppleWorks 6' "
                "ticks=2686\n")
    desktop = "[APP] frontApp='Finder' modal=0 win=0xac82f0 title='Desktop' ticks=2136\n"
    assert not _restoration_seen(desktop + restored)  # no READY yet
    assert not _restoration_seen(desktop + ready + desktop)
    assert _restoration_seen(desktop + ready + restored)
    assert not _restoration_seen(restored + ready)  # a pre-READY restore does not count


def test_finder_settle_accepts_quiet_finder_front_and_refuses_appleworks():
    from sse2e import observe
    # Verbatim tail of run 8 (2026-10-22): Finder went front after Quit, then no more events.
    lines = [
        "[APP] frontApp='Finder' modal=0 win=0xf46020 title='AppleWorks 6' ticks=15249",
        "[APP] frontApp='AppleWorks 6' modal=0 win=0xe25e840 title='Button Bar' ticks=15250",
        "[APP] frontApp='Finder' modal=0 win=0xf46020 title='AppleWorks 6' ticks=15384",
    ]
    events = [observe.parse_app(line) for line in lines]
    assert all(events)
    assert not _finder_settled(events, quiet_since=100.0, now=101.0)
    assert _finder_settled(events, quiet_since=100.0, now=105.0)
    assert not _finder_settled(events[:2], quiet_since=100.0, now=200.0)  # AppleWorks newest
    modal = observe.parse_app("[APP] frontApp='Finder' modal=1 win=0xa5bfd0 title='' ticks=1")
    assert not _finder_settled(events + [modal], quiet_since=100.0, now=200.0)
    noisy = events + [observe.parse_app(
        f"[APP] frontApp='Control Strip Extension' modal=0 win=0xee84180 title='' ticks={n}")
        for n in (1, 2)] + [events[-1]]
    assert _finder_settled(noisy, quiet_since=None, now=0.0)  # original four-event rule


def test_appleworks_smoke_has_zero_cross_runner_imports():
    import ast
    import run_appleworks_smoke as smoke
    path = Path(smoke.__file__).resolve()
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    imported = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            imported.extend(alias.name.split(".")[0] for alias in node.names)
        elif isinstance(node, ast.ImportFrom) and node.module:
            imported.append(node.module.split(".")[0])
    assert not [m for m in imported if m.startswith("run_")]


def test_appleworks_open_finder_path_delegates_to_sse2e_finder(monkeypatch, tmp_path):
    from types import SimpleNamespace
    import run_appleworks_smoke as smoke

    seen = {}

    def fake_open_path(driver, components, **kwargs):
        assert smoke.uidump._foreground_requests.get()
        seen["driver"] = driver
        seen["components"] = components
        seen["kwargs"] = kwargs

    monkeypatch.setattr(smoke.finder_mod, "open_path", fake_open_path)
    runner = SimpleNamespace(dump_dir=tmp_path)
    smoke._open_finder_path(runner, SimpleNamespace(), tmp_path, ("untitled", "Applications (Mac OS 9)"))
    assert seen["components"] == ("untitled", "Applications (Mac OS 9)")
    assert seen["kwargs"]["timeout"] == 60.0


def test_appleworks_await_region_transition_detects_change_and_settle(monkeypatch, tmp_path):
    from PIL import Image
    import run_appleworks_smoke as smoke

    base = tmp_path / "base.png"
    Image.new("RGB", (64, 64), "black").save(base)
    frames = iter(["black", "white", "white", "white"])
    settled = []

    class FakeDriver:
        session = None
        artifacts_dir = tmp_path

        def capture_screen(self, path):
            color = next(frames)
            Image.new("RGB", (64, 64), color).save(path)

        def wait_for_region_settle(self, box, **kwargs):
            settled.append((box, kwargs))
            return True

    monkeypatch.setattr(smoke.time, "sleep", lambda _s: None)
    smoke._await_region_transition(FakeDriver(), base, (0, 0, 32, 32), rms_min=10.0)
    assert len(settled) == 1 and settled[0][0] == (0, 0, 32, 32)


def test_await_region_transition_does_not_advance_on_premature_identical_frames(monkeypatch, tmp_path):
    from PIL import Image
    import run_appleworks_smoke as smoke
    from sse2e import waits

    base = tmp_path / "00-appleworks-folder.png"
    Image.new("RGB", (640, 480), "black").save(base)
    settled = []
    clock = [0.0]

    def fake_sleep(dt):
        clock[0] += dt

    class StuckDriver:
        session = None
        artifacts_dir = tmp_path

        def capture_screen(self, path):
            Image.new("RGB", (640, 480), "black").save(path)

        def wait_for_region_settle(self, box, **kwargs):
            settled.append(box)
            return True

    monkeypatch.setattr(smoke.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(smoke.time, "sleep", fake_sleep)
    with pytest.raises(waits.WaitTimeoutError):
        smoke._await_region_transition(
            StuckDriver(),
            base,
            (30, 140, 260, 280),
            rms_min=8.0,
            step="appleworks_starting_points_open",
            timeout=1.0,
        )
    assert settled == []

    # When Starting Points finally paints after premature identical Finder-folder frames,
    # settle only runs after the visual transition.
    frames = iter(["black", "black", "white"])
    observed_captures = []

    class DelayedTransitionDriver:
        session = None
        artifacts_dir = tmp_path

        def capture_screen(self, path):
            color = next(frames)
            observed_captures.append(color)
            Image.new("RGB", (640, 480), color).save(path)

        def wait_for_region_settle(self, box, **kwargs):
            assert observed_captures[-1] == "white"
            settled.append((box, kwargs))
            return True

    clock[0] = 0.0
    smoke._await_region_transition(
        DelayedTransitionDriver(),
        base,
        (30, 140, 260, 280),
        rms_min=8.0,
        step="appleworks_starting_points_open",
        timeout=5.0,
        settle_timeout=3.0,
    )
    assert observed_captures == ["black", "black", "white"]
    assert len(settled) == 1 and settled[0][0] == (30, 140, 260, 280)


def test_appleworks_smoke_uses_fresh_close_baseline_and_single_quit_log_read(monkeypatch, tmp_path):
    import run_appleworks_smoke as smoke

    source = Path(smoke.__file__).read_text()
    assert 'step="appleworks_starting_points_open"' in source
    assert 'artifacts / "00-appleworks-folder.png"' in source
    assert '_capture(vnc, artifacts, "07b-pre-close")' in source
    assert 'artifacts / "07b-pre-close.png"' in source

    aw_line = "[APP] frontApp='AppleWorks 6' modal=0 win=0x2000 title='Untitled' ticks=110\n"
    finder_line = "[APP] frontApp='Finder' modal=0 win=0x1000 title='AppleWorks 6' ticks=120\n"
    reads = [
        "[READY] desktop settled\n",
        "[READY] desktop settled\n" + aw_line,
        "[READY] desktop settled\n" + aw_line + finder_line,
    ]
    clock = [0.0]

    def fake_monotonic():
        clock[0] += 0.1
        return clock[0]

    class SeqRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return reads.pop(0) if len(reads) > 1 else reads[0]

    monkeypatch.setattr(smoke.finder_mod, "quit_to_finder", lambda *_a, **_kw: None)
    monkeypatch.setattr(smoke.time, "monotonic", fake_monotonic)
    monkeypatch.setattr(smoke.time, "sleep", lambda _s: None)
    non_modal = smoke.guards.GuardPipeline(
        [smoke.guards.DSErrGuard(), smoke.guards.DiskRepairGuard(), smoke.guards.SoftwareUpdateGuard()]
    )
    elapsed = smoke._quit_appleworks_to_finder(
        None,  # type: ignore[arg-type]
        SeqRunner(),  # type: ignore[arg-type]
        None,  # type: ignore[arg-type]
        tmp_path,
        guards_pipeline=non_modal,
    )
    assert elapsed >= 0.0


def test_quit_appleworks_to_finder_uses_foreground_snapshots_and_qualified_guard(
    monkeypatch, tmp_path
):
    import run_appleworks_smoke as smoke

    seen = {}

    class Runner:
        extra_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return "[APP] frontApp='Finder' modal=0 win=0x1 title='AppleWorks 6' ticks=40\n"

    def fake_quit(*_a, **kwargs):
        seen["fg"] = bool(smoke.uidump._foreground_requests.get())
        seen["qualified"] = kwargs.get("qualified")
        return None

    non_modal = smoke.guards.GuardPipeline([smoke.guards.DSErrGuard()])
    monkeypatch.setattr(smoke.finder_mod, "quit_to_finder", fake_quit)
    smoke._quit_appleworks_to_finder(
        None,  # type: ignore[arg-type]
        Runner(),  # type: ignore[arg-type]
        None,  # type: ignore[arg-type]
        tmp_path,
        guards_pipeline=non_modal,
    )
    assert seen == {"fg": True, "qualified": True}

    monkeypatch.undo()

    class MissingGateRunner(Runner):
        extra_env = {"NS_ADB_KEY_TRACE": "1"}

    with pytest.raises(ValueError, match="NS_UI_FOREGROUND_SNAPSHOT"):
        smoke._quit_appleworks_to_finder(
            None,  # type: ignore[arg-type]
            MissingGateRunner(),  # type: ignore[arg-type]
            None,  # type: ignore[arg-type]
            tmp_path,
            guards_pipeline=non_modal,
        )


def test_save_panel_requires_all_three_regions(monkeypatch, tmp_path):
    from types import SimpleNamespace
    import run_appleworks_smoke as smoke

    for missing in (None, 0, 1, 2):
        labels = ["Save", "Document Template", "Save"]
        if missing is not None:
            labels[missing] = ""
        monkeypatch.setattr(smoke.ocr, "read_region",
                            lambda *args, **kwargs: SimpleNamespace(text=labels.pop(0)))
        assert smoke._save_panel_labels(tmp_path / "panel.png") is (missing is None)


def test_late_save_panel_cannot_authorize_typing(monkeypatch, tmp_path):
    from types import SimpleNamespace
    import pytest
    import run_appleworks_smoke as smoke

    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke, "_ocr", lambda path: "Save")

    def late_labels(path):
        now[0] = 21.0
        return True

    monkeypatch.setattr(smoke, "_save_panel_labels", late_labels)
    with pytest.raises(RuntimeError, match="Save dialog"):
        smoke._await_save_dialog(SimpleNamespace(capture=lambda path: None), tmp_path / "panel.png")
