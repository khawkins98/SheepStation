"""Offline unit tests for scenario.py's drive/gate/retry logic via a FakeRunner + FakeVnc.

These exercise the most error-prone part of the harness — the signal-gated drive sequence —
without booting an emulator: a FakeRunner returns scripted `[APP]` log lines, a FakeVnc records
the keys pressed (and can append lines to simulate the guest reacting), and a fake clock makes the
timeouts deterministic and instant.
"""
import pytest

from sse2e import drive, scenario


# --- doubles -------------------------------------------------------------------------------

class FakeRunner:
    """Stand-in for runner.Runner — serves scripted log lines; records shutdown/terminate."""
    def __init__(self, lines=None, wait_code=0):
        self._lines = list(lines or [])
        self.shutdown_requested = False
        self.terminated = False
        self._wait_code = wait_code   # scriptable: an int exit code, or None to model a kill/timeout

    def log_text(self):
        return "\n".join(self._lines)

    def add(self, *lines):           # append lines (e.g. in response to a key press)
        self._lines.extend(lines)

    def request_shutdown(self):
        self.shutdown_requested = True

    def wait(self, timeout=None):
        return self._wait_code

    def terminate(self):
        self.terminated = True


class ExitedRunner(FakeRunner):
    def is_running(self):
        return False


class FakeVnc:
    """Records keys/clicks; optional on_key(name) callback lets a test mutate the FakeRunner so the
    'guest' reacts to input (open a dialog, quit, etc.)."""
    def __init__(self, on_key=None):
        self.keys = []
        self.closed = False
        self._on_key = on_key

    def key(self, name):
        self.keys.append(name)
        if self._on_key:
            self._on_key(name)

    def click(self, x, y):
        self.keys.append(f"click({x},{y})")

    def capture(self, path):
        pass

    def close(self):
        self.closed = True


@pytest.fixture
def fast_clock(monkeypatch):
    """Deterministic, instant time: monotonic reads a counter that `sleep` advances (no real wait).

    Patches BOTH scenario.time and drive.time so call chains that dip into drive.py (where the gate
    helpers now live) see the same fake clock as scenario.py.
    """
    clock = [0.0]
    monkeypatch.setattr(scenario.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(scenario.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))
    monkeypatch.setattr(drive.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(drive.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))
    return clock


def app_line(app, modal=0, win="0x1", title="", ticks=1):
    return f"[APP] frontApp='{app}' modal={modal} win={win} title='{title}' ticks={ticks}"


# --- _await_since --------------------------------------------------------------------------

def test_boot_and_ready_gates_fail_immediately_after_runner_exit(fast_clock):
    r = ExitedRunner()
    assert drive._await_boot_ready(r, 30.0) is None
    assert drive._await_ready(r, 30.0) is False
    assert fast_clock[0] == 0.0


def test_await_ready_records_host_repair_dismissal_in_stats(monkeypatch, fast_clock):
    """A fired host-side dismissal must land in the caller's stats dict, not only stdout --
    that dict is what run_*.py persists into result.json for CI/perf-trend consumption."""
    r = FakeRunner()  # never emits the settled-desktop [READY] signal
    vnc = FakeVnc()
    monkeypatch.setattr(drive.repair, "check_and_dismiss", lambda *a, **k: True)
    stats: dict = {}
    assert drive._await_ready(r, 5.0, vnc=vnc, artifacts=object(), stats=stats) is False
    assert stats["host_repair_dismissed"] is True


def test_await_ready_leaves_stats_untouched_when_no_dismissal_fires(monkeypatch, fast_clock):
    r = FakeRunner()
    vnc = FakeVnc()
    monkeypatch.setattr(drive.repair, "check_and_dismiss", lambda *a, **k: False)
    stats: dict = {}
    assert drive._await_ready(r, 5.0, vnc=vnc, artifacts=object(), stats=stats) is False
    assert "host_repair_dismissed" not in stats


def test_await_ready_without_stats_still_works_when_dismissal_fires(monkeypatch, fast_clock):
    """Positional/no-stats callers (all six existing call sites) must not break when a
    dismissal fires -- `stats` is optional and defaults to None."""
    r = FakeRunner()
    vnc = FakeVnc()
    monkeypatch.setattr(drive.repair, "check_and_dismiss", lambda *a, **k: True)
    assert drive._await_ready(r, 5.0, vnc=vnc, artifacts=object()) is False


def test_await_since_returns_when_predicate_matches(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", modal=1, title="All Done!")])
    assert scenario._await_since(r, 0, lambda e: "All Done" in e.title, 1.0, "bench") is not None


def test_app_transition_gates_fail_immediately_after_runner_exit(fast_clock):
    r = ExitedRunner()
    vnc = FakeVnc()
    assert scenario._await_since(r, 0, lambda _event: True, 30.0, "app") is None
    assert scenario._drive_until(
        r, vnc, "enter", lambda _event: True, "drive", timeout=30.0) is None
    assert scenario._await_front_app(
        r, 0, "Finder", "Photoshop", 30.0) is None
    assert fast_clock[0] == 0.0
    assert vnc.keys == []


def test_await_since_times_out_with_no_match(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", title="main")])
    assert scenario._await_since(r, 0, lambda e: "All Done" in e.title, 1.0, "x") is None


def test_await_since_ignores_lines_before_the_cursor(fast_clock):
    # The matching line is BEFORE `since` -> must NOT match (a stale signal from before the action).
    r = FakeRunner([app_line("Speedometer 4.02", modal=1, title="All Done!"),
                    app_line("Speedometer 4.02", title="main")])
    assert scenario._await_since(r, 1, lambda e: "All Done" in e.title, 0.5, "x") is None


# --- _drive_until --------------------------------------------------------------------------

def test_drive_until_sends_key_and_returns_on_match(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", modal=1, title="splash")])   # baseline (modal)
    # 'enter' makes the guest reach the non-modal main window.
    vnc = FakeVnc(on_key=lambda n: r.add(app_line("Speedometer 4.02", modal=0, title="main"))
                  if n == "enter" else None)
    out = scenario._drive_until(r, vnc, "enter",
                                lambda e: not e.modal and "Speedometer" in e.app,
                                "splash->main", timeout=1.0, resend=0.5)
    assert out is not None
    assert vnc.keys[0] == "enter"          # sent the key, then matched


def test_drive_until_times_out_and_keeps_resending(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", modal=1, title="splash")])   # never goes non-modal
    vnc = FakeVnc()
    out = scenario._drive_until(r, vnc, "enter", lambda e: not e.modal, "x", timeout=1.0, resend=0.3)
    assert out is None
    assert vnc.keys.count("enter") >= 2    # resent as a nudge while waiting


# --- _await_app ----------------------------------------------------------------------------

def test_await_app_matches_substring(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", title="splash")])
    assert scenario._await_app(r, "Speedometer", 1.0) is True


def test_await_app_times_out(fast_clock):
    r = FakeRunner([app_line("Finder", title="Desktop")])
    assert scenario._await_app(r, "Speedometer", 0.5) is False


# --- _await_front_app (the hardened, settle-based gate) ------------------------------------

def test_await_front_app_settles_once_avoid_is_gone(fast_clock):
    r = FakeRunner([
        app_line("Speedometer 4.02", modal=1, title="Save before quitting?"),
        app_line("Finder", title="Desktop"),
        app_line("Control Strip Extension", title="?"),
        app_line("Finder", title="Desktop"),
        app_line("Finder", title="Desktop"),
    ])
    assert scenario._await_front_app(r, 0, want="Finder", avoid="Speedometer",
                                     timeout=1.0, settle=4) is not None


def test_await_front_app_not_fooled_by_spurious_finder_while_app_running(fast_clock):
    # The exact false positive this gate exists to prevent: single 'Finder' frames interleaved with
    # Speedometer while it's STILL frontmost -> the recent window still contains Speedometer.
    r = FakeRunner([
        app_line("Speedometer 4.02", title="main"),
        app_line("Finder", title="Desktop"),        # spurious one-off
        app_line("Speedometer 4.02", title="main"),
        app_line("Finder", title="Desktop"),        # spurious one-off
        app_line("Speedometer 4.02", title="main"),
    ])
    assert scenario._await_front_app(r, 0, want="Finder", avoid="Speedometer",
                                     timeout=0.5, settle=4) is None


def test_await_front_app_times_out_if_want_never_appears(fast_clock):
    r = FakeRunner([app_line("Control Strip Extension", title="?")] * 5)
    assert scenario._await_front_app(r, 0, want="Finder", avoid="Speedometer",
                                     timeout=0.5, settle=4) is None


# --- _save_text_report ---------------------------------------------------------------------

def test_save_text_report_opens_and_commits(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", modal=0, title="main")])

    def on_key(name):
        if name == "super-t":
            r.add(app_line("Speedometer 4.02", modal=1, win="0x9", title=""))   # save dialog (modal)
        elif name == "enter":
            r.add(app_line("Speedometer 4.02", modal=0, win="0x1", title="main"))  # committed

    vnc = FakeVnc(on_key)
    assert scenario._save_text_report(r, vnc) is True
    assert vnc.keys == ["super-t", "enter"]


def test_save_text_report_false_when_no_dialog(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", modal=0, title="main")])
    vnc = FakeVnc()                                  # super-t opens nothing
    assert scenario._save_text_report(r, vnc) is False
    assert vnc.keys == ["super-t"]


# --- _quit_to_finder (the full keyboard quit chain) ----------------------------------------

def test_quit_to_finder_returns_through_save_chain(fast_clock):
    r = FakeRunner([app_line("Speedometer 4.02", modal=0, win="0x1", title="main")])
    state = {"enters": 0}

    def on_key(name):
        if name == "super-q":
            r.add(app_line("Speedometer 4.02", modal=1, win="0x2", title="Save before quitting?"))
        elif name == "enter":
            state["enters"] += 1
            if state["enters"] == 1:                 # Yes -> the record save dialog (another modal)
                r.add(app_line("Speedometer 4.02", modal=1, win="0x3", title=""))
            else:                                    # accept -> Speedometer quits -> Finder
                r.add(app_line("Finder", win="0x10", title="Desktop"),
                      app_line("Control Strip Extension", win="0x11", title="?"),
                      app_line("Finder", win="0x10", title="Desktop"),
                      app_line("Finder", win="0x10", title="Desktop"))

    vnc = FakeVnc(on_key)
    assert scenario._quit_to_finder(r, vnc, timeout=2.0) is True
    assert vnc.keys == ["super-q", "enter", "enter"]   # Cmd-Q + Return through two modals


def test_quit_to_finder_false_when_it_never_leaves_speedometer(fast_clock):
    # Cmd-Q produces no modal and Speedometer stays frontmost -> never settles on the Finder.
    r = FakeRunner([app_line("Speedometer 4.02", modal=0, title="main")])
    vnc = FakeVnc(on_key=lambda n: r.add(app_line("Speedometer 4.02", modal=0, title="main")))
    assert scenario._quit_to_finder(r, vnc, timeout=0.5) is False
    assert vnc.keys[0] == "super-q"


# --- _benchmark_verdict (the "honest PASS" decision) ---------------------------------------

_CLEAN_LOG = "boot...\nShutdown complete.\nPPC-JIT-A64: session 1 ended\n"


def test_benchmark_verdict_passes_on_clean_shutdown():
    ok, _ = scenario._benchmark_verdict(0, _CLEAN_LOG)
    assert ok is True


def test_benchmark_verdict_fails_on_kill_timeout():
    ok, reason = scenario._benchmark_verdict(None, _CLEAN_LOG)   # None == had to kill
    assert ok is False and "timed out" in reason


def test_shutdown_request_goes_through_the_progress_aware_wait(monkeypatch):
    # #2502: the scenario sends the request itself, after the log offset is taken, and hands
    # the runner's own wait()/log_text() to sse2e.shutdown_wait with its base bound.
    seen = {}
    runner = FakeRunner(["[BOOT] host shutdown requested"], wait_code=0)

    def fake_wait(*, poll, read_log, policy, **_):
        seen["requested_first"] = runner.shutdown_requested
        seen["base"] = policy.base_s
        seen["code"] = poll(1.0)
        return scenario.shutdown_wait.WaitResult(policy=policy, exit_code=seen["code"])

    monkeypatch.setattr(scenario.shutdown_wait, "wait_for_shutdown", fake_wait)
    result = scenario._request_and_await_shutdown(runner, 45.0)
    assert seen == {"requested_first": True, "base": 45.0, "code": 0}
    assert result.exit_code == 0 and runner.shutdown_requested


def test_benchmark_verdict_fails_on_exit0_without_shutdown_signatures():
    # The honest-PASS gate: a 0 exit code alone must NOT pass — the guest's real shutdown
    # signatures must be present. Here the atexit line is missing.
    ok, reason = scenario._benchmark_verdict(0, "Shutdown complete.\n")
    assert ok is False and "not clean" in reason


def test_benchmark_verdict_fails_on_nonzero_exit():
    ok, _ = scenario._benchmark_verdict(3, _CLEAN_LOG)
    assert ok is False


# --- _await_finder_via_ui (the introspection-backed Finder gate) ---------------------------

def test_await_finder_via_ui_detects_finder(monkeypatch, fast_clock):
    from sse2e import scenario
    class _W:
        def __init__(self, title, is_dialog=False, visible=True, role=None):
            self.title=title; self.is_dialog=is_dialog; self.visible=visible; self.role=role
    class _Snap:
        def __init__(self, wins, front): self._w=wins; self.windows=wins; self._f=front
        def find(self, *, title=None, title_contains=None, window_class=None, visible=None):
            return [w for w in self._w if title_contains is None or title_contains in w.title]
        def front_window(self): return self._f
    seq = iter([
        _Snap([_W("Speedometer 4.02")], _W("Speedometer 4.02")),   # still up
        _Snap([_W("Desktop", role="desktop")], _W("Desktop", role="desktop")),
        _Snap([_W("Desktop", role="desktop")], _W("Desktop", role="desktop")),
        _Snap([_W("Desktop", role="desktop")], _W("Desktop", role="desktop")),
    ])
    monkeypatch.setattr(scenario.uidump, "snapshot", lambda *a, **k: next(seq))
    assert scenario._await_finder_via_ui(None, "/tmp/x", timeout=5.0) is True


def test_await_finder_via_ui_falls_back_when_unavailable(monkeypatch, fast_clock):
    from sse2e import scenario
    def _boom(*a, **k): raise TimeoutError("no snapshot")
    monkeypatch.setattr(scenario.uidump, "snapshot", _boom)
    assert scenario._await_finder_via_ui(None, "/tmp/x", timeout=2.0) is None   # signals fallback


def test_await_finder_via_ui_rejects_transient_desktop(monkeypatch, fast_clock):
    from sse2e import scenario
    class _W:
        def __init__(self, title, role=None, visible=True, is_dialog=False):
            self.title=title; self.role=role; self.visible=visible; self.is_dialog=is_dialog
    class _Snap:
        def __init__(self, wins, front): self.windows=wins; self._front=front
        def front_window(self): return self._front
    desktop = _W("Desktop", role="desktop")
    color = _W("Color Benchmarks")
    seq = iter([_Snap([desktop], desktop), _Snap([desktop, color], color),
                _Snap([desktop], desktop), _Snap([desktop], desktop), _Snap([desktop], desktop)])
    monkeypatch.setattr(scenario.uidump, "snapshot", lambda *a, **k: next(seq))
    assert scenario._await_finder_via_ui(None, "/tmp/x", timeout=5.0) is True

# #2454: replay the actual nonempty Standard File dialog through the production
# helper. Only the subsequent UI replies/input delivery are scripted; this does
# not assert that a guest wrote the on-disk report.
def _save_default_frame(text=None, nonce="fresh", *, focused=True, complete=True):
    import json
    from pathlib import Path
    data = json.loads((Path(__file__).parent / "fixtures" /
                       "uidump-speedometer-save-default.json").read_text())
    data["nonce"] = nonce
    edit = next(i for i in data["windows"][0]["items"] if i["index"] == 10)
    if text is not None:
        edit["text"] = edit["live"]["text"] = text
        edit["live"]["length"] = len(text)
    edit["live"].update(focused=focused, complete=complete)
    return data


def _save_replace_frame(*, default=False):
    data = _save_default_frame(nonce="replace")
    dialog = data["windows"][0]
    dialog["ptr"] = "0x00abcdef"
    save = next(i for i in dialog["items"] if i.get("text") == "Save")
    save.update(text="Replace", default=default)
    save["live"]["title"] = "Replace"
    dialog["items"] = [save, dict(index=2, type="staticText", enabled=False,
        text='Replace existing "e2e-report"?', rect=save["rect"])]
    return data


def _save_retired_frame():
    data = _save_default_frame(nonce="retired")
    data["windows"] = []
    data["frontWindowIndex"] = -1
    return data


def _replay_report_save(monkeypatch, frames, *, select_existing=True):
    from sse2e import uidump
    runner = FakeRunner()
    actions = []
    seen = []
    pending = list(frames)

    class SaveVnc(FakeVnc):
        def key(self, key):
            actions.append(("key", key, len(seen)))
            if key == "super-t":
                runner.add(app_line("Speedometer 4.02", modal=1))
            if key == "esc":
                runner.add(app_line("Speedometer 4.02"))

        def type_text(self, text, delay=0):
            actions.append(("type", text, len(seen)))

        def click(self, x, y, **kwargs):
            actions.append(("click", (x, y), len(seen)))

    def snapshot(*args, **kwargs):
        frame = pending.pop(0) if len(pending) > 1 else pending[0]
        seen.append(frame)
        return uidump.Snapshot(frame)

    monkeypatch.setattr(uidump, "snapshot", snapshot)
    result = scenario._save_text_report(runner, SaveVnc(), dump_dir="unused",
                                        select_existing=select_existing)
    return result, actions, seen


def test_report_default_filename_delayed_live_readback_and_real_replace(monkeypatch, fast_clock):
    frames = [_save_default_frame(nonce="initial"),
              _save_default_frame(nonce="stale-default"),
              _save_default_frame("", nonce="empty"),
              _save_default_frame("e2e-", nonce="partial"),
              _save_default_frame("e2e-report", nonce="complete"),
              _save_replace_frame(), _save_retired_frame()]
    ok, actions, seen = _replay_report_save(monkeypatch, frames)
    assert ok
    assert actions == [("key", "super-t", 0), ("key", "super-a", 1),
                       ("type", "e2e-report", 1), ("key", "enter", 5),
                       ("click", (436, 372), 6)]
    assert len(seen) == 7


def test_report_already_named_live_field_does_not_edit(monkeypatch, fast_clock):
    ok, actions, _ = _replay_report_save(monkeypatch, [
        _save_default_frame("e2e-report"), _save_replace_frame(default=True),
        _save_retired_frame()])
    assert ok
    assert [a[:2] for a in actions] == [("key", "super-t"),
                                      ("key", "enter"), ("key", "enter")]


@pytest.mark.parametrize("bad", ["focus", "incomplete", "authored", "ambiguous", "length", "save"])
def test_report_default_refuses_unowned_filename_before_typing(monkeypatch, fast_clock, bad):
    import copy
    frame = _save_default_frame()
    items = frame["windows"][0]["items"]
    edit = next(i for i in items if i["index"] == 10)
    if bad == "focus": edit["live"]["focused"] = False
    if bad == "incomplete": edit["live"]["complete"] = False
    if bad == "authored":
        edit["liveState"] = "unavailable"
        edit.pop("live")
    if bad == "ambiguous": items.append(copy.deepcopy(edit))
    if bad == "length": edit["live"]["length"] = 2
    if bad == "save": next(i for i in items if i.get("text") == "Save")["default"] = False
    ok, actions, _ = _replay_report_save(monkeypatch, [frame])
    assert not ok
    assert [a[:2] for a in actions] == [("key", "super-t"), ("key", "esc")]


@pytest.mark.parametrize("change", ["window", "item", "focus", "incomplete", "early-replace"])
def test_report_pending_edit_cannot_change_owner(monkeypatch, fast_clock, change):
    frame = _save_default_frame("e2e-report", nonce="second")
    edit = next(i for i in frame["windows"][0]["items"] if i["index"] == 10)
    if change == "window": frame["windows"][0]["ptr"] = "0x1234"
    if change == "item": edit["index"] = 11
    if change == "focus": edit["live"]["focused"] = False
    if change == "incomplete": edit["live"]["complete"] = False
    if change == "early-replace": frame = _save_replace_frame()
    ok, actions, _ = _replay_report_save(monkeypatch, [_save_default_frame(), frame])
    assert not ok
    assert sum(a[0] == "type" for a in actions) == 1
    assert not any(a[:2] == ("key", "enter") or a[0] == "click" for a in actions)


@pytest.mark.parametrize("text,nonce", [("wrong-name", "new"), ("", "new"),
                                        ("e2e-report", "initial")])
def test_report_readback_cannot_reset_deadline_or_resend(monkeypatch, fast_clock, text, nonce):
    ok, actions, seen = _replay_report_save(monkeypatch, [
        _save_default_frame(nonce="initial"), _save_default_frame(text, nonce=nonce)])
    assert not ok
    assert sum(a[0] == "type" for a in actions) == 1
    assert not any(a[:2] == ("key", "enter") for a in actions)
    assert 15 <= fast_clock[0] < 16
    assert len(seen) > 2


def test_report_selected_existing_requires_replace_not_just_modal_retirement(monkeypatch, fast_clock):
    ok, actions, _ = _replay_report_save(monkeypatch, [
        _save_default_frame(), _save_default_frame("e2e-report", nonce="new"),
        _save_retired_frame()])
    assert not ok
    assert sum(a[:2] == ("key", "enter") for a in actions) == 1


def test_report_nonexisting_new_name_can_commit_without_replace(monkeypatch, fast_clock):
    ok, _, _ = _replay_report_save(monkeypatch, [
        _save_default_frame(), _save_default_frame("e2e-report", nonce="new"),
        _save_retired_frame()], select_existing=False)
    assert ok


def test_report_legacy_empty_field_still_uses_preseeded_list(monkeypatch, fast_clock):
    ok, actions, _ = _replay_report_save(monkeypatch, [
        _save_default_frame("", nonce="initial"), _save_default_frame("", nonce="new"),
        _save_replace_frame(default=True), _save_retired_frame()])
    assert ok
    assert [a[:2] for a in actions] == [("key", "super-t"), ("type", "e2e-report"),
                                      ("key", "enter"), ("key", "enter")]
