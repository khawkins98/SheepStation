"""Offline dispatch controls. Live pixel and stopped-journal gates still apply."""
from types import SimpleNamespace

import pytest

import run_display_baseline as base
import run_host_opengl_pixel as gl
import run_qd_accel_suite as accel
import run_qd_pattern_measure_922 as pattern
import run_sheepstation_w3_qualification as w3


@pytest.fixture
def clock(monkeypatch):
    now = [0.0]
    fake = SimpleNamespace(monotonic=lambda: now[0], sleep=lambda dt: now.__setitem__(0, now[0] + dt))
    for module in (base, accel, gl, w3):
        monkeypatch.setattr(module, "time", fake)
    return fake


def event(app, title, ticks):
    return f"[APP] frontApp='{app}' modal=0 win=0x1234 title='{title}' ticks={ticks}\n"


@pytest.mark.parametrize("app,title,ready,running,done", [
    ("QdBaselineProbe", "QD Baseline", base.QD_READY_RE, base.QD_RUNNING_RE, base.QD_DONE_RE),
    ("QdAccelProbe", "QD Accel", accel.QD_ACCEL_READY_RE, accel.QD_ACCEL_RUNNING_RE, accel.QD_ACCEL_DONE_RE),
    ("QdPatternMeasure", "QD Pattern", pattern.QD_PAT_READY_RE, pattern.QD_PAT_RUNNING_RE, pattern.QD_PAT_DONE_RE),
])
def test_probe_receipts_are_dispatch_relative(monkeypatch, clock, app, title, ready, running, done):
    lines = [event(app, title + " Done", 1), event("Finder", "", 2)]
    guest = SimpleNamespace(log_text=lambda: "".join(lines))
    owner = SimpleNamespace(named=lambda name: name == app)
    snap = SimpleNamespace(foreground_process=owner, modal_active=False, front_window_is_dialog_record=False)
    monkeypatch.setattr(base.finder, "front_window_matches",
                        lambda snap, **kw: kw["title"] == title + " Ready")

    def dispatch(driver, name, *, cursor, **kw):
        assert name == app and kw["parent_title"] == "TestOut"
        lines.append(event(app, title + " Ready", 3))
        return cursor()

    def wait_for(predicate, **kw):
        assert not predicate(snap)
        lines.append(event(app, title + " Ready", 4))
        assert predicate(snap)

    monkeypatch.setattr(base.finder, "dispatch_open", dispatch)
    keys = []
    driver = SimpleNamespace(wait_for=wait_for, type_text=lambda key, **kw: keys.append(key))
    assert base.launch_qd_probe(guest, driver, app, title + " Ready", ready,
                                launch_timeout=35, log_timeout=15) == 4
    for key, result in [("g", done), ("q", base.FINDER_RETURN_RE)]:
        keys.clear()
        assert base.drive_qd_key(guest, driver, key, result, timeout=3) is None
        assert keys == [key, key]

    def deliver(key, **kw):
        keys.append(key)
        if key == "q":
            lines.append(event("Finder", "", 7))
        elif len(keys) == 2:
            lines.append(event(app, title + " Done", 6))

    keys.clear()
    driver.type_text = deliver
    match = base.drive_qd_key(guest, driver, "g", done, running=running, timeout=3)
    assert keys == ["g", "g"] and match.group(2) == "6"
    assert base.drive_qd_key(guest, driver, "q", base.FINDER_RETURN_RE, timeout=3).group(1) == "7"


@pytest.mark.parametrize("drive", [accel._drive_qd_accel_probe_once, w3.drive_qd_accel_probe_with_journal_flush])
@pytest.mark.parametrize("drop", ["stall", "q", None])
def test_accel_and_w3_require_both_keys(clock, monkeypatch, tmp_path, drive, drop):
    lines = [event("QdAccelProbe", "QD Accel Done", 1), event("Finder", "", 2)]
    keys = []

    def send(key, **kw):
        keys.append(key)
        if key == "g":
            lines.append(event("QdAccelProbe", "QD Accel Running", 4))
            if drop != "stall":
                lines.append(event("QdAccelProbe", "QD Accel Done", 5))
        elif drop != "q":
            lines.append(event("Finder", "", 6))

    guest = SimpleNamespace(log_text=lambda: "".join(lines))
    driver = SimpleNamespace(type_text=send)
    console = SimpleNamespace(capture=lambda path: None)
    monkeypatch.setattr(base.finder, "open_path", lambda *a, **k: None)
    monkeypatch.setattr(base.finder, "close_to_desktop", lambda *a, **k: None)
    monkeypatch.setattr(base, "launch_qd_probe", lambda *a, **k: 3)
    monkeypatch.setattr(base, "_image_sha256", lambda path: ("", (800, 600)))
    monkeypatch.setattr(w3, "collapse_control_strip_if_overlapping", lambda *a: {})
    args = guest, driver, console, tmp_path / "capture.png", 800, 600
    if drop:
        with pytest.raises(RuntimeError, match="Done" if drop == "stall" else "Finder"):
            drive(*args)
        if drop == "stall":
            assert keys == ["g"]  # Running suppresses retries even on timeout.
    else:
        result = drive(*args)
        assert result["finder_return_ticks"] == 6 and result["guest_phase_ticks"] == 2
        assert keys == ["g", "q"]


TERM = "[OPENGL-SPIKE] selector=408 msr=00000000 query-write=0\n"
SUMMARY = "[OPENGL-SPIKE] summary swaps=6 rejected=0 swap-us=5 readback-us=3 max-swap-us=2 timed=1\n"


def test_bridge_requires_fresh_termination_and_summary(clock):
    stale = SUMMARY + TERM
    guest = SimpleNamespace(log_text=lambda: stale)
    with pytest.raises(RuntimeError, match="selector=408"):
        gl.await_bridge_exit(guest, len(stale))
    guest.log_text = lambda: stale + SUMMARY + TERM
    gl.await_bridge_exit(guest, len(stale))
    assert gl.check_bridge(guest.log_text(), len(stale), 6)
    for tail in ("", TERM, TERM + SUMMARY, SUMMARY, SUMMARY + TERM + TERM):
        with pytest.raises(RuntimeError):
            gl.check_bridge(stale + tail, len(stale), 6)


def test_front_buffer_requires_exit_and_stopped_pixels_without_swaps():
    journal = """app-entry
entry-word=00000000
getmemfragment=0
findsymbol=0
guest-query=2048
triangle-metadata=pass agl=1.1 gpu=1 memory=33554432 depth=16 stencil=0 strings=1 lights=8
front-finish=pass
triangle=pass
closeconnection=0
app-exit
"""
    assert gl.check_bridge(TERM, 0, 0) == []
    gl.check_journal(journal, front_buffer=True)
    for log in ("", SUMMARY + TERM, SUMMARY.replace("timed=1", "timed=0") + TERM):
        with pytest.raises(RuntimeError):
            gl.check_bridge(log, 0, 0)
    for bad in ("", journal * 2, journal.replace("front-finish=pass", "")):
        with pytest.raises(RuntimeError):
            gl.check_journal(bad, front_buffer=True)


def test_correctness_route_distinguishes_boot_and_probe_witnesses(monkeypatch):
    from pathlib import Path

    monkeypatch.syspath_prepend(str(Path(__file__).resolve().parents[2] / "tools" / "guest-testbench"))
    import run_opengl_correctness_922 as correctness

    cva = "[OPENGL-SPIKE] cva=1 (NS_OPENGL_SPIKE_CVA)\n"
    summary = SUMMARY.replace("swaps=6", "swaps=19")
    hosted = correctness.mode_spec("hosted-indexed-cva-on")
    stale = cva + summary + TERM
    for tail in (TERM, summary, summary + TERM.replace("query-write=0", "query-write=1"),
                 TERM + summary, summary + TERM + TERM):
        with pytest.raises(RuntimeError, match="bridge exit"):
            correctness.check_gl_route(stale + tail, len(stale), hosted)
    assert correctness.check_gl_route(stale + summary + TERM, len(stale), hosted) == (
        ["1"], [dict(swaps=19, rejected=0, swap_us=5, readback_us=3, max_swap_us=2, timed=1)])
    with pytest.raises(RuntimeError, match="cva=1"):
        correctness.check_gl_route(cva + stale + summary + TERM, len(cva + stale), hosted)

    apple = correctness.mode_spec("apple-indexed")
    assert correctness.check_gl_route("Finder\n", 7, apple) == ([], [])
    for unexpected in (cva, summary, TERM):
        with pytest.raises(RuntimeError, match="apple-gl"):
            correctness.check_gl_route(unexpected, len(unexpected), apple)
