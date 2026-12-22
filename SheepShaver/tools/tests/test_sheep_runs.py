#!/usr/bin/env python3
"""Pin `sheep runs` (#2207): one row per RUNNING emulator, named like its window, read-only.

The processes here are real but harmless stand-ins: `/bin/sleep` for a slot's emulator (the lease
names `/bin/sleep` as its binary, and the view matches an emulator by pid liveness plus that
name, exactly as ss-reap.sh does), and a compiled stub for the unleased case, which needs a
process with a chosen name. Nothing boots.

Run: python3 -m unittest test_sheep_runs   (from SheepShaver/tools/)
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
from sheeplib import runs  # noqa: E402

TITLE = "slot 3 · #2207 · tools/sheep-runs · i2207-view"
CC = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")


def hermetic_path(path: str | None) -> str:
    """PATH for this module's children, independent of the caller's shell (#2588).

    `sheep` is `#!/usr/bin/env python3` and refuses Python < 3.11, so a PATH whose first
    `python3` is the system 3.9 (`env -i`, cron, launchd) made the CLI cases exit 1 instead
    of running; and `launcher_of()` names a shell launcher through `lsof`, which lives in
    /usr/sbin. Put this interpreter's directory first and the system admin dirs last, so the
    children run the Python running the test. It adds directories only; it does not pin
    which `lsof` or `cc` a host has, and it is not a claim that `sheep` works on 3.9.
    """
    parts = [os.path.dirname(sys.executable)]
    parts += [p for p in (path or os.defpath).split(os.pathsep) if p and p not in parts]
    parts += [p for p in ("/usr/sbin", "/sbin") if p not in parts]
    return os.pathsep.join(parts)


_SAVED_PATH = None


def setUpModule():
    global _SAVED_PATH
    _SAVED_PATH = os.environ.get("PATH")
    os.environ["PATH"] = hermetic_path(_SAVED_PATH)


def tearDownModule():
    if _SAVED_PATH is None:
        os.environ.pop("PATH", None)
    else:
        os.environ["PATH"] = _SAVED_PATH


def tree_digest(root: Path) -> dict[str, str]:
    """Every path under root with its content hash and mtime: any write shows up."""
    out = {}
    for p in sorted(root.rglob("*")):
        st = p.stat()
        body = hashlib.sha256(p.read_bytes()).hexdigest() if p.is_file() else "dir"
        out[str(p.relative_to(root))] = f"{body}:{st.st_mtime_ns}:{st.st_mode}"
    return out


# HANG BOUND, not an assertion: `sheep runs` is a short-lived CLI and no test claims it is
# fast; a fixed 30 s timed out at load5 about 60 with nothing wrong.
HANG_S = 120


def wait_for(pred, timeout=HANG_S):
    """Poll instead of a fixed sleep: a loaded shared host makes fixed waits flaky."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        value = pred()
        if value:
            return value
        time.sleep(0.05)
    raise AssertionError("condition not met within %.1fs" % timeout)


class Fixture(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.tmp = Path(self._tmp.name)
        self.root = self.tmp / "slots"
        self.procs: list[subprocess.Popen] = []
        self.addCleanup(self._stop)

    def _stop(self):
        for p in self.procs:
            p.kill()
            p.wait(timeout=30)

    def sleeper(self) -> subprocess.Popen:
        p = subprocess.Popen(["/bin/sleep", "600"])
        self.procs.append(p)
        return p

    def stub(self, name: str, env: dict | None = None) -> subprocess.Popen:
        # A compiled stub, not a copy of /bin/sleep: macOS SIGKILLs a copied platform binary
        # at exec. Never name it SheepShaver -- see unleased_runs().
        if not CC:
            self.skipTest("needs a C compiler to build a process with a chosen name")
        exe = self.tmp / name
        if not exe.exists():
            src = self.tmp / "stub.c"
            src.write_text("#include <unistd.h>\nint main(void){sleep(600);return 0;}\n")
            subprocess.run([CC, "-o", str(exe), str(src)], check=True, timeout=120)
        p = subprocess.Popen([str(exe)], env=env)
        self.procs.append(p)
        return p

    def lease(self, slot: int, emu_pid: int, binary: str = "/bin/sleep", env: str = "",
              log: str = "", age: int = 75):
        d = self.root / f"slot{slot}"
        rundir = d / "runs" / "r1"
        rundir.mkdir(parents=True)
        if log:
            (rundir / "boot.log").write_text(log)
        (d / "lease").write_text(
            f"slot={slot}\nlabel=i2207-view\nwrapper_pid={os.getpid()}\n"
            f"start={int(time.time()) - age}\nrundir={rundir}\nbinary={binary}\n"
            f"timeout=540\nenv={env}\nemu_pid={emu_pid}\n")


class SlotRowsCase(Fixture):
    def test_live_slot_is_one_row_named_like_its_window(self):
        emu = self.sleeper()
        self.lease(3, emu.pid,
                   env=f"NS_TIME_SCALE=1 NS_M18_ASSET=/a b/c.elf NS_WINDOW_TITLE={TITLE}",
                   log="[BOOT] start\n[JIT] warm\n\n")
        rows, leased = runs.slot_runs(self.root, time.time(), 120)
        self.assertEqual(len(rows), 1)
        r = rows[0]
        self.assertEqual((r.where, r.emu_pid, r.title), ("slot3", emu.pid, TITLE))
        self.assertEqual(r.last_line, "[JIT] warm")
        self.assertEqual(r.timeout_s, 540)
        self.assertGreaterEqual(r.elapsed_s, 75)
        self.assertIn(emu.pid, leased)

    def test_finished_slot_is_not_a_row(self):
        dead = self.sleeper()
        dead.kill()
        dead.wait(timeout=30)
        self.lease(0, dead.pid)
        self.assertEqual(runs.slot_runs(self.root, time.time(), 120)[0], [])

    def test_reused_pid_is_not_a_running_emulator(self):
        # The lease says SheepShaver; the live pid is something else. Same guard as ss-reap.
        other = self.sleeper()
        self.lease(1, other.pid, binary="/x/SheepShaver")
        self.assertEqual(runs.slot_runs(self.root, time.time(), 120)[0], [])

    def test_a_reused_pid_is_not_that_leases_emulator(self):
        # #2246, the realistic shape: a stale lease whose emulator started an hour ago,
        # and its pid now held by a fresh process with the same name. A reused pid is
        # always YOUNGER than the lease, so only a recorded emu_start can tell them apart.
        emu = self.sleeper()
        self.lease(4, emu.pid, age=3600)
        lease = self.root / "slot4" / "lease"
        lease.write_text(lease.read_text() + f"emu_start={int(time.time()) - 3600}\n")
        rows, leased = runs.slot_runs(self.root, time.time(), 120)
        self.assertEqual(rows, [])
        self.assertNotIn(emu.pid, leased, "it must fall through to the unleased scan")

    def test_the_leases_own_emulator_matches_its_emu_start(self):
        emu = self.sleeper()
        self.lease(4, emu.pid)
        lease = self.root / "slot4" / "lease"
        lease.write_text(lease.read_text() + f"emu_start={int(time.time())}\n")
        self.assertEqual([r.emu_pid for r in runs.slot_runs(self.root, time.time(), 120)[0]], [emu.pid])

    def test_lease_without_title_falls_back_to_slot_and_label(self):
        emu = self.sleeper()
        self.lease(2, emu.pid)
        self.assertEqual(runs.slot_runs(self.root, time.time(), 120)[0][0].title,
                         "slot 2 · i2207-view")


class UnleasedRowsCase(Fixture):
    def test_an_e2e_emulator_is_found_and_named_from_its_environment(self):
        env = dict(os.environ, NS_WINDOW_TITLE="e2e · #? · main · run_smoke")
        emu = self.stub("fake-e2e-emu", env=env)
        rows = wait_for(lambda: [r for r in runs.unleased_runs(set(), 120, name="fake-e2e-emu")
                                 if r.emu_pid == emu.pid])
        self.assertEqual(rows[0].title, "e2e · #? · main · run_smoke")
        self.assertEqual(rows[0].where, f"pid {emu.pid}")

    def test_a_leased_emulator_is_not_listed_twice(self):
        emu = self.stub("fake-e2e-emu")
        rows = runs.unleased_runs({emu.pid}, 120, name="fake-e2e-emu")
        self.assertNotIn(emu.pid, [r.emu_pid for r in rows])


class LauncherCase(Fixture):
    def test_a_shell_launcher_is_named_by_its_working_directory(self):
        # Agents launch through `zsh -c '<preamble> && ss-slot-boot.sh ...'`; that command
        # line is noise, while the shell's cwd is the agent's worktree.
        sh = subprocess.Popen(["/bin/sh", "-c", "/bin/sleep 600; true"], cwd=str(self.tmp))
        self.procs.append(sh)
        kid = wait_for(lambda: subprocess.run(["pgrep", "-P", str(sh.pid)], capture_output=True,
                                              text=True, timeout=60).stdout.split())
        self.addCleanup(lambda: subprocess.run(["kill", kid[0]], timeout=60))
        self.assertEqual(runs.launcher_of(int(kid[0])),
                         ("a shell", os.path.realpath(self.tmp)))

    def test_a_command_under_its_own_cwd_is_shortened(self):
        wt = "/Users/x/wt/2043-v5"
        self.assertEqual(runs.relative_to_cwd(f"{wt}/SheepShaver/tools/sheep boot --label a", wt),
                         "./SheepShaver/tools/sheep boot --label a")
        # Only a true path prefix: a sibling worktree whose name extends this one is kept.
        self.assertEqual(runs.relative_to_cwd(f"{wt}b/tools/sheep boot", wt),
                         f"{wt}b/tools/sheep boot")
        self.assertEqual(runs.relative_to_cwd("run_smoke.py", wt), "run_smoke.py")
        self.assertEqual(runs.relative_to_cwd("/usr/bin/python3 x.py", "/"), "/usr/bin/python3 x.py")


def af0_lines(*values: str) -> str:
    """UI-AUTH exit samples in ui_auth.h's shape (ss-screen-verdict.py owns the parser)."""
    out = []
    for i, v in enumerate(values):
        out.append(f"[UI-AUTH] RECORD phase=x kind=y ns={1000 + i}")
        out.append("[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 "
                   f"domain=0 hex={v}")
    return "\n".join(out) + "\n"


class EndedRunsCase(unittest.TestCase):
    """The 'just ended' section: did the boot I just watched actually work?"""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)

    def run_dir(self, slot: int, name: str, *, log: str, ui_auth: bool = True,
                verdict: str | None = "NONE", exit_code: str = "0", ended_ago: int = 60,
                timed_out: bool = False):
        d = self.root / f"slot{slot}" / "runs" / name
        d.mkdir(parents=True)
        env = f"NS_TIME_SCALE=1 {'NS_UI_AUTH=1 ' if ui_auth else ''}NS_WINDOW_TITLE=slot {slot} · #9 · b · {name}"
        (d / "launch").write_text(f"label={name}\nenv={env}\n")
        (d / "boot.log").write_text("[BOOT] x\n" + log)
        if timed_out:
            (d / ".timeout-fired").mkdir()
        marker = d / "boot.log"
        if verdict is not None:
            marker = d / "verdict"
            marker.write_text(f"schema=ss-slot-verdict/1\nverdict={verdict}\nexit={exit_code}\n")
        t = time.time() - ended_ago
        os.utime(marker, (t, t))
        return d

    def ended(self) -> dict:
        return {e.title.rsplit(" · ", 1)[1]: e for e in runs.ended_runs(self.root, time.time())}

    def test_bomb_no_error_and_the_unmeasured_kinds(self):
        self.run_dir(0, "bomb", log=af0_lines("ffff", "0000", "0002", "0000", "000a"))
        self.run_dir(1, "clean", log=af0_lines("ffff", "0000"), verdict="PASS", ended_ago=120)
        self.run_dir(2, "died", log="", ended_ago=180)
        self.run_dir(3, "unarmed", log="", ui_auth=False, ended_ago=240)
        self.run_dir(4, "nosnap", log="[UI-AUTH] SNAPSHOT UNAVAILABLE timeout_ms=250 "
                                      "no-live-fallback NOT-MEASURED\n", ended_ago=250)
        got = self.ended()
        self.assertEqual(got["bomb"].af0, "BOMB 0002 dsAddressErr, last 000a")
        # Strided samples: never "clean", and never a screen verdict.
        self.assertEqual(got["clean"].af0, "no error sampled (ffff>0000)")
        self.assertEqual(got["clean"].outcome, "boot verdict PASS")
        self.assertIn("armed, but no exit samples", got["died"].af0)
        self.assertIn("not in the launch record", got["unarmed"].af0)
        self.assertIn("snapshot unavailable", got["nosnap"].af0)

    def test_outcome_names_timeouts_and_does_not_call_a_wrapper_code_the_emulators(self):
        self.run_dir(0, "to", log="", timed_out=True, exit_code="0")
        self.run_dir(1, "crash", log="", exit_code="70", ended_ago=90)
        self.run_dir(2, "fail", log="", verdict="FAIL", exit_code="3", ended_ago=100)
        got = self.ended()
        self.assertEqual(got["to"].outcome, "timed out · boot verdict NONE (no --expect)")
        self.assertEqual(got["crash"].outcome, "emulator exit 70 · boot verdict NONE (no --expect)")
        self.assertEqual(got["fail"].outcome, "boot verdict FAIL")   # 3 is the wrapper's code

    def test_a_killed_run_without_a_verdict_is_listed_not_hidden(self):
        self.run_dir(0, "killed", log="", verdict=None)
        self.assertIn("no verdict: interrupted or killed", self.ended()["killed"].outcome)

    def test_the_live_run_is_not_listed_as_ended(self):
        d = self.run_dir(0, "live", log="", verdict=None)
        (self.root / "slot0" / "lease").write_text(f"wrapper_pid={os.getpid()}\nrundir={d}\n")
        self.assertEqual(runs.ended_runs(self.root, time.time()), [])

    def test_newest_first_and_old_runs_are_left_to_the_census(self):
        self.run_dir(0, "older", log="", ended_ago=300)
        self.run_dir(0, "newer", log="", ended_ago=30)
        self.run_dir(1, "stale", log="", ended_ago=runs.ENDED_WINDOW_S + 60)
        names = [e.title.rsplit(" · ", 1)[1] for e in runs.ended_runs(self.root, time.time())]
        self.assertEqual(names, ["newer", "older"])

    def test_the_af0_block_is_found_at_the_end_of_a_large_log(self):
        big = "x" * (2 * runs.AF0_TAIL_BYTES) + "\n"
        self.run_dir(0, "big", log=big + "[UI-AUTH] BEGIN end=CPU_SNAPSHOT\n" + af0_lines("0003"))
        self.assertEqual(self.ended()["big"].af0, "BOMB 0003 dsIllInstErr")

    def test_a_tail_cut_through_the_exit_block_is_unmeasured_not_clean(self):
        # Phase 0 (with the error) is printed before phase 1; if the tail starts between
        # them only a clean phase 1 is left. Without the block's BEGIN it must not judge.
        phase0 = "[UI-AUTH] BEGIN end=CPU_SNAPSHOT\n" + af0_lines("000a")
        filler = "y" * (runs.AF0_TAIL_BYTES + 1000) + "\n"
        self.run_dir(0, "cut", log=phase0 + filler + af0_lines("0000"))
        self.assertIn("exit block not within the last 1 MB", self.ended()["cut"].af0)

    def test_a_broken_parser_costs_the_field_not_the_board(self):
        saved = runs._SV_MODULE
        self.addCleanup(setattr, runs, "_SV_MODULE", saved)
        runs._SV_MODULE = "SyntaxError: mid-edit"
        self.run_dir(0, "p", log=af0_lines("000a"))
        self.assertIn("parser unavailable", self.ended()["p"].af0)

    def test_section_renders_under_the_live_rows(self):
        self.run_dir(0, "bomb", log=af0_lines("000a"), exit_code="70")
        out = runs.render([], 120, runs.ended_runs(self.root, time.time()))
        self.assertIn("no emulators running", out)
        self.assertIn("slot runs ended in the last 15 min", out)
        self.assertIn("not a screen verdict", out)
        self.assertIn("$AF0 BOMB 000a dsLineFErr", out)


class LiveAf0Case(unittest.TestCase):
    """#2235: $AF0 from the emulator's AF0-LIVE lines, never implying health wrongly."""

    def log(self, text: str) -> Path:
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        p = Path(d.name) / "boot.log"
        p.write_text(text)
        return p

    @staticmethod
    def live(*pairs, first="none", cap=False) -> str:
        prev, out = first, []
        for t_ms, to in pairs:
            out.append(f"[UI-AUTH] AF0-LIVE t_ms={t_ms} phase=1 from={prev} to={to}")
            prev = to
        if cap:
            out.append("[UI-AUTH] AF0-LIVE CAP lines=256 further transitions only in the exit block")
        return "[UI-AUTH] ARMED first-eligible-DR-callback\n" + "\n".join(out) + "\n"

    def test_no_error_yet(self):
        out = runs.live_af0(self.log(self.live((0, "ffff"), (900, "0000"))))
        self.assertTrue(out.startswith("no error sampled yet; now 0000, last change t+0s"), out)
        self.assertTrue(out.endswith("(live)"))

    def test_hold_lines_show_sampling_is_alive(self):
        text = self.live((0, "0000"), (100, "ffff")) + \
            "[UI-AUTH] AF0-LIVE HOLD t_ms=60100 phase=0 value=ffff samples=600\n" + \
            "[UI-AUTH] AF0-LIVE HOLD t_ms=120100 phase=1 value=ffff samples=600\n"
        out = runs.live_af0(self.log(text))
        self.assertIn("now ffff, last change t+0s, still sampled at t+120s (phase 1)", out)
        self.assertIn("no later sample line yet", runs.live_af0(self.log(self.live((0, "ffff")))))

    def test_a_stopped_sampler_is_called_out(self):
        # 2026-09-30: a VM-on boot that stalled before the DR arena printed two lines in
        # its first 100 ms and nothing for 200 s; its value must read as stale.
        log = self.log(self.live((0, "0000"), (100, "ffff")))
        self.assertIn("NO SAMPLE for 200s: sampling stopped, value is stale", runs.live_af0(log, 200))
        self.assertNotIn("NO SAMPLE", runs.live_af0(log, 60))

    def test_current_error_names_the_first(self):
        out = runs.live_af0(self.log(self.live((0, "0000"), (536000, "0002"), (540000, "000a"))))
        self.assertTrue(out.startswith("BOMB 0002 dsAddressErr at t+536s; now 000a, last change t+540s"), out)

    def test_an_error_that_cleared_is_still_reported(self):
        out = runs.live_af0(self.log(self.live((0, "0000"), (10000, "0003"), (10100, "0000"))))
        self.assertTrue(out.startswith("BOMB 0003 dsIllInstErr at t+10s; now 0000"), out)

    def test_a_window_that_misses_the_start_never_says_no_error(self):
        # The only surviving line may be the error CLEARING (from=0002 to=0000): the
        # from= side still counts, and an unread start is said, not assumed clean.
        saved = runs.LIVE_SCAN_BYTES
        self.addCleanup(setattr, runs, "LIVE_SCAN_BYTES", saved)
        runs.LIVE_SCAN_BYTES = 120
        text = self.live((0, "0000"), (5000, "0002")) + "x" * 400 + "\n" + \
            "[UI-AUTH] AF0-LIVE t_ms=9000 phase=1 from=0002 to=0000\n"
        self.assertTrue(runs.live_af0(self.log(text)).startswith("BOMB 0002 dsAddressErr"))
        clean_tail = self.live((0, "0000")) + "x" * 400 + "\n" + \
            "[UI-AUTH] AF0-LIVE t_ms=9000 phase=1 from=ffff to=0000\n"
        self.assertIn("earlier lines not read", runs.live_af0(self.log(clean_tail)))

    def test_after_the_cap_the_value_is_unknown(self):
        out = runs.live_af0(self.log(self.live((0, "0000"), (1000, "0002"), cap=True)))
        self.assertIn("last value before the cap 0002", out)
        self.assertIn("current value unknown until exit", out)
        self.assertNotIn("now ", out)

    def test_armed_without_lines_and_not_armed_say_why(self):
        self.assertIn("armed, no live sample yet",
                      runs.live_af0(self.log("[UI-AUTH] ARMED x\n[BOOT] y\n")))
        self.assertIn("unarmable: needs NS_VM_SELECTOR_CENSUS=1",
                      runs.live_af0(self.log("[UI-AUTH] UNARMABLE needs NS_VM_SELECTOR_CENSUS=1; "
                                             "NOT-MEASURED\n")))
        self.assertIn("no [UI-AUTH] ARMED line in the first 64 KB",
                      runs.live_af0(self.log("[BOOT] y\n")))

    def test_an_ended_run_without_an_exit_block_falls_back_to_live_lines(self):
        # 9 of 21 armed runs on 2026-09-30 ended in a TERM drain with no exit block;
        # their AF0-LIVE lines are the only $AF0 record.
        out = runs.af0_summary(self.log(self.live((0, "0000"), (3000, "000a"))), True)
        self.assertTrue(out.startswith("BOMB 000a dsLineFErr at t+3s"), out)
        self.assertIn("from live lines, exit block absent", out)
        self.assertNotIn("(live)", out)

    def test_a_cut_off_exit_block_says_so(self):
        text = "[UI-AUTH] BEGIN end=CPU_SNAPSHOT\n" + af0_lines("0000", "ffff")
        self.assertEqual(runs.af0_summary(self.log(text), True),
                         "unmeasured (exit block cut off; its error records may be missing)")
        # The common real shape: every armed run on a current binary also has live
        # lines. The label must say "cut off", not "absent".
        out = runs.af0_summary(self.log(self.live((0, "0000")) + text), True)
        self.assertIn("exit block cut off", out)
        self.assertNotIn("absent", out)

    def test_the_exit_block_wins_when_present(self):
        text = self.live((0, "0000")) + "[UI-AUTH] BEGIN end=CPU_SNAPSHOT\n" + af0_lines("0003")
        self.assertEqual(runs.af0_summary(self.log(text), True), "BOMB 0003 dsIllInstErr")

    def test_the_emulators_format_strings_match_the_parser(self):
        # Producer pinned to consumer offline, with no boot.
        src = (TOOLS.parent / "src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp").read_text(errors="replace")
        self.assertIn('"[UI-AUTH] AF0-LIVE t_ms=%llu phase=%u from=%s to=%04x\\n"', src)
        self.assertIn('"[UI-AUTH] AF0-LIVE CAP lines=256 further transitions only in the exit block\\n"', src)
        self.assertIn('"[UI-AUTH] AF0-LIVE HOLD t_ms=%llu phase=%u value=%04x samples=%llu\\n"', src)
        self.assertRegex("[UI-AUTH] AF0-LIVE HOLD t_ms=60000 phase=1 value=ffff samples=600",
                         runs._AF0_HOLD_RE)
        # A HOLD line must never be read as a change line.
        self.assertIsNone(runs._AF0_LIVE_RE.search("[UI-AUTH] AF0-LIVE HOLD t_ms=1 phase=1 value=ffff samples=1"))
        self.assertRegex("[UI-AUTH] AF0-LIVE t_ms=12 phase=0 from=none to=ffff", runs._AF0_LIVE_RE)


class RenderCase(unittest.TestCase):
    def row(self, **kw):
        base = dict(kind="slot", where="slot0", emu_pid=1, title="t", elapsed_s=30,
                    timeout_s=60, launcher="", launcher_cwd="", boot_log=None, last_line="")
        base.update(kw)
        return runs.Run(**base)

    def test_overdue_run_is_flagged(self):
        self.assertIn("1m05s of 1m00s OVER", runs.render([self.row(elapsed_s=65)], 120))
        self.assertNotIn("OVER", runs.render([self.row(elapsed_s=59)], 120))

    def test_a_long_cwd_keeps_its_end(self):
        cwd = "/private/tmp/claude-501/-Users-someone-long/scratchpad/wt-1164-bracket"
        out = runs.render([self.row(launcher="a shell", launcher_cwd=cwd)], 45)
        self.assertIn("wt-1164-bracket", out)
        self.assertIn("…", out)

    def test_empty_view_points_at_the_census(self):
        self.assertIn("ss-reap.sh --list", runs.render([], 120))


class CliCase(Fixture):
    def sheep(self, *args, check=True):
        env = dict(os.environ, NS_SLOTS_ROOT=str(self.root))
        return subprocess.run([str(TOOLS / "core/sheep"), "runs", *args], capture_output=True,
                              text=True, env=env, check=check, timeout=HANG_S)

    def test_the_view_writes_nothing_under_the_slot_root(self):
        emu = self.sleeper()
        self.lease(3, emu.pid, env=f"NS_WINDOW_TITLE={TITLE}", log="x\n")
        self.lease(0, 999999)
        before = tree_digest(self.root)
        self.assertIn(TITLE, self.sheep().stdout)
        self.assertEqual(tree_digest(self.root), before)
        self.assertTrue(runs.pid_alive(emu.pid), "the view must never signal a process")

    def test_watch_has_a_floor(self):
        # 0 would be a busy loop of ps/lsof on a host where others take timing measurements.
        proc = self.sheep("--watch", "0", check=False)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("at least 1 second", proc.stderr)

    def test_tail_of_a_missing_slot_is_a_clear_error(self):
        proc = self.sheep("--tail", "6", check=False)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("slot6 has no boot log", proc.stderr)


class JsonBoardCase(Fixture):
    """#2207: `sheep runs --json` is what SheepStation's Runs window reads."""

    def test_json_is_one_line_with_the_same_rows(self):
        emu = self.sleeper()
        self.lease(3, emu.pid, env=f"NS_WINDOW_TITLE={TITLE}", log="x\n")
        env = dict(os.environ, NS_SLOTS_ROOT=str(self.root))
        out = subprocess.run([str(TOOLS / "core/sheep"), "runs", "--json"], capture_output=True,
                             text=True, env=env, check=True, timeout=HANG_S).stdout
        self.assertEqual(len(out.strip().splitlines()), 1, "the app reads the LAST line")
        board = json.loads(out)
        self.assertEqual(board["schema"], "sheep-runs/1")
        mine = [r for r in board["running"] if r["emu_pid"] == emu.pid]
        self.assertEqual(len(mine), 1)
        self.assertEqual((mine[0]["title"], mine[0]["where"]), (TITLE, "slot3"))
        self.assertIsInstance(mine[0]["boot_log"], str)
        self.assertIn("ended", board)


class DigestIsSensitiveCase(unittest.TestCase):
    """Positive control for the read-only test: the digest must notice a write."""

    def test_a_rewrite_changes_the_digest(self):
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / "lease"
            f.write_text("a=1\n")
            before = tree_digest(Path(tmp))
            time.sleep(0.01)
            f.write_text("a=1\n")   # same bytes, new mtime
            self.assertNotEqual(tree_digest(Path(tmp)), before)


class HelpersCase(unittest.TestCase):
    def test_env_value_keeps_spaces_inside_a_value(self):
        rec = "A=1 NS_WINDOW_TITLE=slot 0 · #? · x y NS_M18_ASSET=/p q/r B=2"
        self.assertEqual(runs.env_value(rec, "NS_WINDOW_TITLE"), "slot 0 · #? · x y")
        self.assertEqual(runs.env_value(rec, "NS_M18_ASSET"), "/p q/r")
        self.assertIsNone(runs.env_value(rec, "MISSING"))

    def test_etime(self):
        self.assertEqual(runs._etime_seconds("05:03"), 303)
        self.assertEqual(runs._etime_seconds("02:00:01"), 7201)
        self.assertEqual(runs._etime_seconds("1-00:00:00"), 86400)


if __name__ == "__main__":
    unittest.main()
