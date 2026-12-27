"""Offline tests for the #2502 progress-aware shutdown wait (sse2e/shutdown_wait.py).

Every test drives a fake clock and a scripted boot log; nothing sleeps or launches.
"""
from __future__ import annotations

import pytest

from sse2e import shutdown_wait as sw

REQUEST = "[BOOT] host shutdown requested — ADB Power key down"


class FakeHost:
    """A process that exits at `exit_at` (or never) and a log whose lines appear on a schedule."""

    def __init__(self, lines: list[tuple[float, str]], exit_at: float | None = None,
                 code: int = 0, load5: float | None = 1.0) -> None:
        self.t = 0.0
        self.lines = sorted(lines, key=lambda item: item[0])
        self.sent = 0
        self.exit_at = exit_at
        self.code = code
        self.load5 = load5
        self.polls = 0

    def clock(self) -> float:
        return self.t

    def poll(self, timeout: float) -> int | None:
        self.polls += 1
        assert self.polls < 10000, "wait loop did not terminate"
        target = self.t + timeout
        if self.exit_at is not None and self.exit_at <= target:
            self.t = max(self.t, self.exit_at)
            return self.code
        self.t = target
        return None

    def read(self) -> str:
        out = []
        while self.sent < len(self.lines) and self.lines[self.sent][0] <= self.t:
            out.append(self.lines[self.sent][1] + "\n")
            self.sent += 1
        return "".join(out)

    def load(self):
        if self.load5 is None:
            return None
        return {"load1": self.load5, "load5": self.load5}


def region(t: float, base: int) -> tuple[float, str]:
    return (t, f"[JIT {t:.2f}s] first compile in 64KB region {base:08x} (pc={base + 0x100:08x})")


def run(host: FakeHost, base: float = 90.0, cap: float = 300.0, log: bool = True):
    policy = sw.WaitPolicy(base_s=base, cap_s=cap)
    return sw.wait_for_shutdown(poll=host.poll, read_log=host.read if log else None,
                                policy=policy, clock=host.clock, load=host.load)


# --- ProgressScanner -------------------------------------------------------------------------

def test_scanner_counts_nothing_before_the_in_band_request():
    scanner = sw.ProgressScanner()
    before = scanner.feed("[JIT 1.00s] first compile in 64KB region 00100000 (pc=00100000)\n"
                          "[BOOT] Power key up; waiting\n", 1.0)
    assert before == [] and not scanner.armed
    after = scanner.feed(REQUEST + "\n[BOOT] Power key up; waiting\n", 2.0)
    assert [e["detail"] for e in after] == ["keyUp"]


def test_scanner_phase_markers_and_app_tuples_count_once():
    scanner = sw.ProgressScanner()
    scanner.feed(REQUEST + "\n", 0.0)
    text = ("[BOOT] no visible/actionable Shut Down dialog yet; continuing to wait without input\n"
            "[APP] frontApp='Finder' modal=0 win=0xabdb70 title='Mac OS 9.2.2' ticks=1\n"
            "[APP] frontApp='Mac OS Install' modal=0 win=0xed609d0 title='Install' ticks=2\n")
    first = scanner.feed(text, 1.0)
    assert [e["kind"] for e in first] == ["app", "app"]
    # The 10-18 run4 shape: the same two tuples alternating and the same wait line repeating
    # is a stall, not progress.
    assert scanner.feed(text * 5, 2.0) == []
    assert scanner.feed("[BOOT] confirming stable Shut Down dialog (ADB Return, attempt 1)\n"
                        "[BOOT] confirming stable Shut Down dialog (ADB Return, attempt 2)\n",
                        3.0) == [{"kind": "phase", "detail": "confirmSent", "t": 3.0}]
    assert scanner.confirmed


def test_scanner_ignores_lines_that_print_during_a_stall():
    scanner = sw.ProgressScanner()
    scanner.feed(REQUEST + "\n", 0.0)
    noise = (
        "[GCLK] guest_s=120.907 wall_s=121.136 cpu_s=unread nap_s=4.241 ratio=1.002\n"
        "[HB 2m] blocks=454M (0.9M/s) comp=136416 | rss=199MB cpu=27% | exc=1\n"
        "[NK-SPLIT] alive since_arm=120.5s mode=redirect+fetch\n"
        "[JIT 90.46s] JIT cache flush, blocks compiled so far: 131072\n"
        "[MMIO-SITE-DIRECT] gen=1 reason=flush site=0x1 op=read\n"
        "[POWER-RECEIPT] when=confirmed+20s kind=shutdown t=+44.1s phase=6 verdict=none\n"
    )
    assert scanner.feed(noise, 1.0) == []
    assert scanner.last_hb_cpu_percent == 27
    assert scanner.receipts and scanner.receipts[0].startswith("[POWER-RECEIPT] when=confirmed")


def test_scanner_regions_partial_lines_and_ack():
    scanner = sw.ProgressScanner()
    scanner.feed(REQUEST + "\n[JIT 5.00s] first compile in 64KB re", 0.0)
    events = scanner.feed("gion 0E830000 (pc=0e839150)\n", 1.0)
    assert events == [{"kind": "region", "detail": "0e830000", "t": 1.0}]
    ack = scanner.feed("[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.\n", 2.0)
    assert ack[0]["detail"] == "acknowledged" and scanner.acknowledged
    # A [CUDA] line that is not an acknowledgement is not progress.
    assert scanner.feed("[CUDA] authentic guest unrelated note\n", 3.0) == []


# --- pure rules --------------------------------------------------------------------------------

def test_next_deadline_extends_only_with_recent_progress_and_below_cap():
    policy = sw.WaitPolicy(base_s=90.0)
    assert sw.next_deadline(policy, 90.0, 90.0, 10.0) == 120.0
    assert sw.next_deadline(policy, 90.0, 90.0, 61.0) is None
    assert sw.next_deadline(policy, 290.0, 290.0, 0.0) == 300.0
    assert sw.next_deadline(policy, 300.0, 300.0, 0.0) is None


def test_classify_expiry_never_passes_and_needs_progress_and_load_for_unmeasured():
    policy = sw.WaitPolicy(base_s=90.0)
    assert sw.classify_expiry(policy, 61.0, 50.0)[0] == "FAIL"           # stalled, any load
    assert sw.classify_expiry(policy, 5.0, 11.7)[0] == "UNMEASURED"      # progressing, loaded
    assert sw.classify_expiry(policy, 5.0, 4.0)[0] == "FAIL"             # threshold is strict
    assert "unreadable" in sw.classify_expiry(policy, 5.0, None)[1]      # no load is no evidence
    assert sw.classify_expiry(policy, 5.0, None)[0] == "FAIL"
    for since in (0.0, 30.0, 60.0, 61.0, 500.0):
        for load5 in (None, 0.0, 4.0, 100.0):
            assert sw.classify_expiry(policy, since, load5)[0] in {"FAIL", "UNMEASURED"}


def test_policy_env_cap_and_opt_out():
    assert sw.WaitPolicy.for_base(90.0, {}).cap_s == 300.0
    assert sw.WaitPolicy.for_base(90.0, {sw.CAP_ENV: "0"}).cap_s == 90.0      # extension off
    assert sw.WaitPolicy.for_base(120.0, {sw.CAP_ENV: "200"}).cap_s == 200.0
    for bad in ("abc", "-5", "nan"):
        with pytest.raises(ValueError):
            sw.WaitPolicy.for_base(90.0, {sw.CAP_ENV: bad})


# --- wait loop with a fake clock ------------------------------------------------------------------

def test_prompt_exit_returns_the_code_without_extensions():
    host = FakeHost([(0.5, REQUEST), (8.0, "[BOOT] confirming stable Shut Down dialog")],
                    exit_at=9.0)
    result = run(host)
    assert result.exit_code == 0 and result.verdict == "EXITED" and result.extensions == []
    assert result.confirmed and "confirm" in result.load


def test_stall_after_confirm_fails_at_the_base_bound():
    # #2082 mode B / MicroBug shape: progress stops early, nothing new for the window.
    host = FakeHost([(0.5, REQUEST), (20.0, "[BOOT] Power key up; waiting"),
                     (25.0, "[BOOT] confirming stable Shut Down dialog")]
                    + [(30.0 + i, "[GCLK] guest_s=1 wall_s=1") for i in range(200)],
                    load5=11.7)
    result = run(host)
    assert result.timed_out and result.verdict == "FAIL"
    assert result.extensions == [] and 90.0 <= result.elapsed_s < 92.0
    assert "stalled" in result.reason


def test_load_confounded_progress_to_the_cap_is_unmeasured():
    # The 2026-10-20 shape: new code regions keep arriving every ~15 s at load5 ~11.
    lines = [(0.5, REQUEST), (26.0, "[BOOT] confirming stable Shut Down dialog")]
    lines += [region(30.0 + 15.0 * i, 0x0e800000 + (i << 16)) for i in range(25)]
    host = FakeHost(lines, load5=11.7)
    result = run(host)
    assert result.timed_out and result.verdict == "UNMEASURED"
    assert result.reason.startswith(sw.LOAD_CONFOUNDED)
    assert 300.0 <= result.elapsed_s < 302.0 and result.deadline_s == 300.0
    assert len(result.extensions) == 7                      # 90 -> 120 -> ... -> 300
    assert result.error_text().startswith("UNMEASURED: load-confounded shutdown")
    assert sw.TIMEOUT_TEXT in result.error_text()
    assert set(result.load) == {"request", "confirm", "timeout"}


def test_same_progress_on_a_quiet_host_is_a_fail():
    lines = [(0.5, REQUEST)] + [region(10.0 * i, 0x0e800000 + (i << 16)) for i in range(40)]
    result = run(FakeHost(lines, load5=1.5))
    assert result.verdict == "FAIL" and "slow shutdown" in result.reason


def test_progress_then_stall_extends_then_fails_as_a_stall():
    lines = [(0.5, REQUEST)] + [region(10.0 * i, 0x0e800000 + (i << 16)) for i in range(1, 11)]
    result = run(FakeHost(lines, load5=20.0))
    assert result.verdict == "FAIL" and "stalled" in result.reason
    assert result.extensions and result.elapsed_s < 300.0


def test_exit_after_extensions_is_returned_not_scored():
    lines = [(0.5, REQUEST)] + [region(10.0 * i, 0x0e800000 + (i << 16)) for i in range(1, 15)]
    result = run(FakeHost(lines, exit_at=140.0, code=0, load5=11.0))
    assert result.exit_code == 0 and result.verdict == "EXITED"
    assert [e["newDeadlineS"] for e in result.extensions] == [120.0, 150.0]


def test_unconsumed_request_and_no_log_never_extend():
    regions = [region(10.0 * i, 0x0e800000 + (i << 16)) for i in range(1, 40)]
    unarmed = run(FakeHost(regions, load5=11.0))            # no in-band request line
    assert unarmed.verdict == "FAIL" and not unarmed.armed and unarmed.extensions == []
    blind = run(FakeHost([(0.5, REQUEST)] + regions, load5=11.0), log=False)
    assert blind.verdict == "FAIL" and blind.extensions == []


def test_a_base_shorter_than_the_window_never_extends_without_an_event():
    # sse2e scenario bases are 30-60 s, below the 60 s window. The request alone is not
    # progress, so a guest that never answers it is not extended there either.
    host = FakeHost([(0.5, REQUEST)] + [(1.0 + i, "[GCLK] guest_s=1 wall_s=1")
                                        for i in range(100)], load5=30.0)
    result = run(host, base=30.0)
    assert result.extensions == [] and 30.0 <= result.elapsed_s < 32.0
    assert result.verdict == "FAIL" and "after the request" in result.reason
    assert result.to_dict()["sinceLastProgressS"] is None


def test_unreadable_load_at_the_cap_is_fail():
    lines = [(0.5, REQUEST)] + [region(10.0 * i, 0x0e800000 + (i << 16)) for i in range(40)]
    result = run(FakeHost(lines, load5=None))
    assert result.verdict == "FAIL" and result.load["timeout"] is None


def test_cap_opt_out_restores_the_fixed_bound():
    lines = [(0.5, REQUEST)] + [region(10.0 * i, 0x0e800000 + (i << 16)) for i in range(40)]
    result = run(FakeHost(lines, load5=11.0), cap=90.0)
    assert result.extensions == [] and 90.0 <= result.elapsed_s < 92.0
    # Progress at a cap equal to the base is still classified by the same rule.
    assert result.verdict == "UNMEASURED"


def test_log_tail_reads_only_new_bytes(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text("old line\n")
    tail = sw.LogTail(log)
    assert tail.read() == ""
    with log.open("a") as handle:
        handle.write(REQUEST + "\npart")
    assert tail.read() == REQUEST + "\npart"
    assert tail.read() == ""
    assert sw.LogTail(tmp_path / "missing.log").read() == ""


def test_text_tail_slices_a_growing_string():
    text = {"v": "boot\n"}
    tail = sw.TextTail(lambda: text["v"])
    text["v"] += REQUEST + "\n"
    assert tail.read() == REQUEST + "\n"
    assert tail.read() == ""


def test_to_dict_is_json_ready():
    import json
    result = run(FakeHost([(0.5, REQUEST)], exit_at=3.0))
    record = result.to_dict()
    assert record["schema"] == sw.SCHEMA and record["outcome"] == "exited"
    json.dumps(record)


def test_pid_poll_sees_a_non_child_exit_and_a_live_pid(tmp_path):
    import os
    import subprocess
    import sys
    proc = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
    try:
        assert sw.pid_poll(proc.pid)(0.3) is None  # alive at the bound
    finally:
        proc.kill()
        proc.wait()  # reaped here, as the slot wrapper's own `wait` reaps its emulator
    assert sw.pid_poll(proc.pid)(1.0) == 0


def test_cli_requests_shutdown_by_sigusr1_and_reports_exit(tmp_path):
    import json
    import subprocess
    import sys
    log = tmp_path / "boot.log"
    log.write_text("before the request\n")
    child = (
        "import signal, sys, time\n"
        "def on(_s, _f):\n"
        f"    open({str(log)!r}, 'a').write({REQUEST!r} + '\\n')\n"
        "    sys.exit(0)\n"
        "signal.signal(signal.SIGUSR1, on)\n"
        "print('armed', flush=True)\n"
        "time.sleep(30)\n")
    proc = subprocess.Popen([sys.executable, "-c", child], stdout=subprocess.PIPE, text=True)
    try:
        assert proc.stdout.readline().strip() == "armed"
        cli = subprocess.Popen([sys.executable, "-I", sw.__file__, "--pid", str(proc.pid),
                                "--log", str(log), "--base", "20"],
                               stdout=subprocess.PIPE, text=True)
        proc.wait(timeout=20)  # reap promptly, as the wrapper does
        out, _ = cli.communicate(timeout=30)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
    record = json.loads(out)
    assert cli.returncode == 0
    assert record["outcome"] == "exited" and record["exitCode"] is None
    assert record["requestSeenInLog"] is True
    assert record["policy"]["capS"] == 20.0  # fixed bound: no progress extension


# --- v2 P-core + RUSAGE_INFO_V4 starvation tests ---------------------------------------------

def test_classify_expiry_v2_boundaries_and_fail_closed():
    policy = sw.WaitPolicy(base_s=90.0)

    # Stalled always FAILs regardless of telemetry.
    assert sw.classify_expiry(
        policy, 61.0, load5=50.0,
        telemetry={"d_wall": 10.0, "d_cpu": 1.0, "d_runnable": 8.0, "pcore_non_self_busy": 95.0},
    )[0] == "FAIL"

    # cpu_share == 0.40 is NOT < 0.40 -> FAIL even if starvation and P-core busy are high.
    assert sw.classify_expiry(
        policy, 5.0, load5=12.0,
        telemetry={"d_wall": 10.0, "d_cpu": 4.0, "d_runnable": 9.0, "pcore_non_self_busy": 90.0},
    )[0] == "FAIL"

    # cpu_share < 0.40, starvation == 0.30 (not > 0.30), pcore == 75.0 (not > 75.0) -> FAIL.
    assert sw.classify_expiry(
        policy, 5.0, load5=12.0,
        telemetry={"d_wall": 10.0, "d_cpu": 3.0, "d_runnable": 6.0, "pcore_non_self_busy": 75.0},
    )[0] == "FAIL"

    # Starved by runqueue wait (> 0.30) even when load5 <= 4 and pcore <= 75 -> UNMEASURED.
    verdict, _ = sw.classify_expiry(
        policy, 5.0, load5=1.2,
        telemetry={"d_wall": 10.0, "d_cpu": 3.5, "d_runnable": 7.0, "pcore_non_self_busy": 20.0},
    )
    assert verdict == "UNMEASURED"

    # Saturated P-cores (> 75%) with low cpu_share (< 0.40) -> UNMEASURED.
    verdict, _ = sw.classify_expiry(
        policy, 5.0, load5=1.0,
        telemetry={"d_wall": 10.0, "d_cpu": 3.5, "d_runnable": 3.6, "pcore_non_self_busy": 75.1},
    )
    assert verdict == "UNMEASURED"

    # Decaying load5 > 4 while emulator is NOT starved and P-cores are quiet -> FAIL.
    verdict, _ = sw.classify_expiry(
        policy, 5.0, load5=19.5,
        telemetry={"d_wall": 10.0, "d_cpu": 2.5, "d_runnable": 2.7, "pcore_non_self_busy": 15.0},
    )
    assert verdict == "FAIL"

    # Missing/unreadable telemetry fails closed (never UNMEASURED).
    for bad in (
        {"d_wall": None, "d_cpu": 1.0, "d_runnable": 5.0, "pcore_non_self_busy": 90.0},
        {"d_wall": 10.0, "d_cpu": None, "d_runnable": 5.0, "pcore_non_self_busy": 90.0},
        {"d_wall": 10.0, "d_cpu": 1.0, "d_runnable": None, "pcore_non_self_busy": 90.0},
        {"d_wall": 10.0, "d_cpu": 1.0, "d_runnable": 5.0, "pcore_non_self_busy": None},
    ):
        verdict, reason = sw.classify_expiry(policy, 5.0, load5=15.0, telemetry=bad)
        assert verdict == "FAIL" and "unreadable" in reason


def test_wait_for_shutdown_uses_v2_telemetry_eliminating_load5_deadzone():
    lines = [(0.5, REQUEST)] + [region(10.0 * i, 0x0e800000 + (i << 16)) for i in range(40)]

    # Decaying load5=15.0 from earlier work, but P-cores quiet & no starvation -> FAIL (no confound).
    host_quiet = FakeHost(lines, load5=15.0)
    quiet_v2 = sw.wait_for_shutdown(
        poll=host_quiet.poll,
        read_log=host_quiet.read,
        policy=sw.WaitPolicy(base_s=90.0, cap_s=300.0),
        clock=host_quiet.clock,
        load=host_quiet.load,
        telemetry=lambda: {"d_wall": 20.0, "d_cpu": 6.0, "d_runnable": 6.2, "pcore_non_self_busy": 18.0},
    )
    assert quiet_v2.verdict == "FAIL"
    assert quiet_v2.telemetry["pcore_non_self_busy"] == 18.0

    # Quiet load5=1.5, but real RUSAGE_INFO_V4 starvation -> UNMEASURED.
    host_starved = FakeHost(lines, load5=1.5)
    starved_v2 = sw.wait_for_shutdown(
        poll=host_starved.poll,
        read_log=host_starved.read,
        policy=sw.WaitPolicy(base_s=90.0, cap_s=300.0),
        clock=host_starved.clock,
        load=host_starved.load,
        telemetry=lambda: {"d_wall": 20.0, "d_cpu": 5.0, "d_runnable": 14.0, "pcore_non_self_busy": 40.0},
    )
    assert starved_v2.verdict == "UNMEASURED"
    assert starved_v2.to_dict()["hostTelemetry"]["d_runnable"] == 14.0

    # Unreadable telemetry -> FAIL (never UNMEASURED).
    host_missing = FakeHost(lines, load5=15.0)
    missing_v2 = sw.wait_for_shutdown(
        poll=host_missing.poll,
        read_log=host_missing.read,
        policy=sw.WaitPolicy(base_s=90.0, cap_s=300.0),
        clock=host_missing.clock,
        load=host_missing.load,
        telemetry=lambda: None,
    )
    assert missing_v2.verdict == "FAIL"
