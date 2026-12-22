#!/usr/bin/env python3
"""Offline exact-child controls for ss-slot-boot's DUMP-DONE grace window.

No emulator or guest is launched. A fake child handles SIGTERM, emits the same
dump sentinels as SheepShaver, and either exits or deliberately stalls.
"""

import os
import select
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
MAIN_UNIX = TOOLS.parent / "src" / "Unix" / "main_unix.cpp"
BANNER = "PowerPC CPU emulator by dumpdone-fixture"
ARMED = "[FIXTURE] SIGTERM handler armed"

# Load-robust bounds (#2063). The wrapper's --timeout is a real wall clock, so the
# tests below never ask a loaded host to beat one:
# - WATCHDOG_S is a deadline a healthy early-exit run never reaches; the wait
#   ends on the fake child's own exit.
# - PROMPT_S separates the two regimes: a healthy run finishes in seconds even
#   under `taskpolicy -b` with CPU spinners, while a regression that waits out
#   the watchdog (#1894) or the 600 s crash-report wait below takes longer.
# - HANG_S only turns a real hang into a failure.
# - TERM_LADDER: a TERM-path case needs the child's handler armed BEFORE the
#   wrapper's deadline. A slow Python start that loses that race is a
#   non-measurement, not a result, so it retries with a doubled deadline and
#   every property is asserted on the attempt that armed in time.
WATCHDOG_S = 300
PROMPT_S = 150
HANG_S = 900
CRASH_REPORT_WAIT_S = 600
TERM_LADDER = (1, 2, 4, 8, 16, 32)


def _default_sigint() -> None:
    signal.signal(signal.SIGINT, signal.SIG_DFL)


def _killpg_quietly(pgid: int) -> None:
    try:
        os.killpg(pgid, signal.SIGKILL)
    except ProcessLookupError:
        pass


class DumpDoneWaitCase(unittest.TestCase):
    def _run(self, *, term_delay: float = 0, term_exit: int | None = None,
             grace: int = 2, handle_term: bool = True, initial_exit: int | None = None):
        if initial_exit is not None:
            # The child exits by itself; the watchdog must never be the event.
            return self._run_once(timeout=WATCHDOG_S, term_delay=term_delay,
                                  term_exit=term_exit, grace=grace,
                                  handle_term=handle_term, initial_exit=initial_exit)
        for timeout in TERM_LADDER:
            run = self._run_once(timeout=timeout, term_delay=term_delay,
                                 term_exit=term_exit, grace=grace,
                                 handle_term=handle_term, initial_exit=None)
            # The default-disposition case has no handler to race.
            if not handle_term or ARMED in run[3]:
                return run
        self.fail(f"fake child never armed its SIGTERM handler before any of "
                  f"the --timeout deadlines {TERM_LADDER}")

    def _run_once(self, *, timeout: int, term_delay: float, term_exit: int | None,
                  grace: int, handle_term: bool, initial_exit: int | None):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            child_pid = root / "child.pid"
            prefs = root / "fixture.prefs"
            prefs.write_text("machine newworld\n", encoding="utf-8")
            emulator = root / "fake-emulator"
            emulator.write_text(
                "#!/usr/bin/env python3\n"
                "import os, signal, time\n"
                f"open({str(child_pid)!r}, 'w').write(str(os.getpid()))\n"
                f"print({BANNER!r}, flush=True)\n"
                + ("def on_term(_signum, _frame):\n"
                   "    print('[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context', flush=True)\n"
                   "    print('[DUMP-DONE] atexit dumps complete', flush=True)\n"
                   f"    time.sleep({term_delay!r})\n"
                   + (f"    raise SystemExit({term_exit})\n" if term_exit is not None else "")
                   + "signal.signal(signal.SIGTERM, on_term)\n"
                   + f"print({ARMED!r}, flush=True)\n" if handle_term else "")
                + (f"raise SystemExit({initial_exit})\n" if initial_exit is not None else "")
                + "while True:\n"
                "    time.sleep(1)\n",
                encoding="utf-8",
            )
            emulator.chmod(0o755)
            started = time.monotonic()
            result = None
            alive_after = False
            process = None
            try:
                process = subprocess.Popen(
                    [str(SLOT_BOOT), "--slot", "0", "--timeout", str(timeout),
                     "--grace", str(grace), "--binary", str(emulator),
                     "--prefs", str(prefs)],
                    text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    start_new_session=True,
                    env={**os.environ, "NS_SLOTS_ROOT": str(root / "slots"),
                         # Private lease root: on a shared host another agent's
                         # --exclusive boot holds /tmp/ss-host-exclusive for
                         # minutes, and this fixture would queue behind it and
                         # blow its wall-time bounds.
                         "NS_HOST_EXCLUSIVE_ROOT": str(root / "host-exclusive"),
                         "NS_SLOT_DUMP_GRACE": str(grace),
                         # A timed-out run must not wait for a crash report.
                         # Making that wait long turns a regression into a
                         # PROMPT_S failure rather than a few extra seconds
                         # that load could hide or imitate.
                         "NS_SLOT_CRASH_REPORT_WAIT": str(CRASH_REPORT_WAIT_S)},
                )
                stdout, stderr = process.communicate(timeout=HANG_S)
                result = subprocess.CompletedProcess(
                    process.args, process.returncode, stdout, stderr)
            except subprocess.TimeoutExpired:
                # The test owns this new session, including the wrapper watchdog.
                # Clean the fixture as a unit, then preserve the timeout failure.
                assert process is not None
                os.killpg(process.pid, signal.SIGKILL)
                process.wait(timeout=30)
                raise
            finally:
                # A failing wrapper/test must not leak its exact fixture child.
                if child_pid.exists():
                    pid = int(child_pid.read_text(encoding="utf-8"))
                    try:
                        os.kill(pid, 0)
                        alive_after = True
                    except ProcessLookupError:
                        pass
                    if alive_after:
                        os.kill(pid, signal.SIGKILL)
            fields = {}
            if result is not None:
                lines = [line for line in result.stdout.splitlines()
                         if line.startswith("SLOT=")]
                if lines:
                    fields = dict(field.split("=", 1)
                                  for field in lines[-1].split())
            boot_log = Path(fields["LOG"]).read_text(encoding="utf-8")
            return result, time.monotonic() - started, alive_after, boot_log

    def test_production_drain_starts_atexit_then_dump_done_exits_zero(self):
        """Pin the real two-stage drain, which the fake child deliberately models."""
        source = MAIN_UNIX.read_text(encoding="utf-8")
        drain = source.index("static void *ns_term_dump_drain")
        drain_end = source.index("\n}\n", drain) + 3
        drain_body = source[drain:drain_end]
        draining_set = drain_body.index("g_ns_term_draining = 1")
        begin_atexit = drain_body.index("exit(1)")
        self.assertLess(draining_set, begin_atexit,
                        "drain must select its _exit(0) branch before starting atexit")
        registered = source.index("static void ns_register_late_atexit_dumps")
        dump_done = source.index('[DUMP-DONE] atexit dumps complete', registered)
        final_exit = source.index("_exit(g_ns_term_draining ? 0 : (int)g_ns_intended_exit_code)", dump_done)
        self.assertLess(dump_done, final_exit,
                        "DUMP-DONE must flush before the drain-only _exit(0)")

    def test_clean_child_exit_is_not_timeout(self):
        result, elapsed, alive_after, boot_log = self._run(initial_exit=0)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("TIMED_OUT=0", result.stdout)
        self.assertIn("EXIT=0", result.stdout)
        # Returned on the child's exit, not on the WATCHDOG_S deadline.
        self.assertLess(elapsed, PROMPT_S)
        self.assertNotIn("[TERM-DUMP]", boot_log)
        self.assertFalse(alive_after, "wrapper left the exact child alive")

    def test_controlled_drain_exit_zero_is_preserved(self):
        result, elapsed, alive_after, boot_log = self._run(term_delay=0.2, term_exit=0, grace=3)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("TIMED_OUT=1", result.stdout)
        self.assertIn("EXIT=0", result.stdout)
        self.assertLess(elapsed, PROMPT_S)
        self.assertIn("[TERM-DUMP] SIGTERM received", boot_log)
        self.assertIn("[DUMP-DONE] atexit dumps complete", boot_log)
        self.assertFalse(alive_after, "wrapper left the exact child alive")

    def test_raw_nonzero_after_term_is_preserved_for_collector_refusal(self):
        result, _, alive_after, boot_log = self._run(term_delay=0.1, term_exit=1, grace=3)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("TIMED_OUT=1", result.stdout)
        self.assertIn("EXIT=1", result.stdout)
        self.assertIn("[DUMP-DONE] atexit dumps complete", boot_log)
        self.assertFalse(alive_after, "wrapper left the exact child alive")

    def test_unhandled_sigterm_normalizes_to_timeout_124(self):
        result, _, alive_after, boot_log = self._run(grace=2, handle_term=False)
        self.assertEqual(result.returncode, 124, result.stderr)
        self.assertIn("TIMED_OUT=1", result.stdout)
        self.assertIn("EXIT=124", result.stdout)
        self.assertNotIn("[TERM-DUMP]", boot_log)
        self.assertFalse(alive_after, "wrapper left the exact child alive")

    def test_dump_done_then_stall_is_killed_after_grace(self):
        result, elapsed, alive_after, boot_log = self._run(term_delay=8, grace=2)
        self.assertEqual(result.returncode, 137, result.stderr)
        self.assertIn("TIMED_OUT=1", result.stdout)
        self.assertIn("EXIT=137", result.stdout)
        # The grace was honoured (a lower bound only grows under load), and the
        # killed child did not then wait for a crash report (CRASH_REPORT_WAIT_S).
        self.assertGreaterEqual(elapsed, 2.7)
        self.assertLess(elapsed, PROMPT_S)
        self.assertIn("[DUMP-DONE] atexit dumps complete", boot_log)
        self.assertFalse(alive_after, "wrapper left the exact child alive")


class WatchdogTimerCase(unittest.TestCase):
    """Run actual timer functions with mocked waits; no child PID can become stale."""

    def test_grace_uses_timer_and_cancel_after_completed_pause_has_no_child_target(self):
        source = SLOT_BOOT.read_text(encoding="utf-8")
        begin = source.index("wait_for_dump_or_exit() {")
        waiter = source[begin:source.index("\n}\n", begin) + 3]
        begin = source.index("        watchdog_pause() {")
        pause = source[begin:source.index("\n        }\n", begin) + 11]
        trap = "        trap 'exit 0' TERM"
        self.assertEqual(source.count(trap), 1)

        def probe(body):
            return subprocess.run(["bash", "-c", "set -eu\n" + body],
                                  text=True, capture_output=True, timeout=5)

        # The real grace loop must enter its timer callback. The old foreground
        # sleep loses that in-band witness; it is not an equivalent implementation.
        setup = ("GRACE=1; DUMP_GRACE=1; calls=0\n"
                 "kill() { calls=$((calls + 1)); [[ $calls == 1 ]]; }\n"
                 "sleep() { printf 'UNOWNED:%s\\n' \"$1\"; }\n"
                 "timer_pause() { printf 'TIMER:%s\\n' \"$1\"; }\n")
        call = "\nwait_for_dump_or_exit 123 timer_pause\n"
        self.assertEqual(waiter.count('"$pause" 1'), 1)
        good = probe(setup + waiter + call)
        old_grace = probe(setup + waiter.replace('"$pause" 1', 'sleep 1') + call)
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertEqual(good.stdout, "TIMER:1\n")
        self.assertEqual(old_grace.stdout, "UNOWNED:1\n")
        self.assertIn('wait_for_dump_or_exit "$EMU_PID" watchdog_pause', source)

        # Deliver TERM after the actual pause returns. A prior child-based design
        # still published a reaped PID here; the timer trap must signal/reap none.
        primitives = ("WD_TIMER_FD=23\n"
                      "read() { printf 'READ:%s\\n' \"$*\"; return 142; }\n"
                      "kill() { printf 'STALE-KILL:%s\\n' \"$*\"; }\n"
                      "wait() { printf 'STALE-WAIT:%s\\n' \"$*\"; }\n")
        call = ("\nwatchdog_pause 1\nprintf 'COMPLETED\\n'\n"
                "builtin kill -TERM \"$$\"\nprintf 'AFTER-CANCEL\\n'\n")
        good = probe(primitives + pause + "\n" + trap + call)
        stale_target = probe(primitives + pause + "\n" + trap.replace(
            "exit 0", "kill 123; wait 123; exit 0") + call)
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertEqual(good.stdout, "READ:-r -t 1 -u 23 WD_TICK\nCOMPLETED\n")
        self.assertIn("STALE-KILL:123", stale_target.stdout)
        self.assertIn("STALE-WAIT:123", stale_target.stdout)
        self.assertNotEqual(stale_target.stdout, good.stdout, "stale-target mutant escaped the control")

    def test_timer_preserves_inherited_descriptors_and_closes_only_its_own(self):
        source = SLOT_BOOT.read_text(encoding="utf-8")
        begin = source.index('WD_TIMER_FD=""\nclose_watchdog_timer_fd() {')
        end = source.index('\n(\n    close_watchdog_timer_fd\n', begin)
        setup = source[begin:end]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            payload = ("import errno, fcntl, os, sys\n"
                       "os.write(7, b'child7\\n'); os.write(10, b'child10\\n')\n"
                       "try: fcntl.fcntl(int(sys.argv[1]), fcntl.F_GETFD)\n"
                       "except OSError as exc: assert exc.errno == errno.EBADF\n"
                       "else: raise AssertionError('timer descriptor escaped')\n")
            driver = ("set -eu\n"
                      f"exec 7>{shlex.quote(str(root / 'fd7'))}\n"
                      f"exec 10>{shlex.quote(str(root / 'fd10'))}\n"
                      f"RUNDIR={shlex.quote(str(root))}; TIMEOUT=1\n"
                      "die() { printf '%s\\n' \"$*\" >&2; exit 2; }\n" + setup +
                      '\nsaved=$WD_TIMER_FD\n[[ $saved != 7 && $saved != 10 ]]\n' +
                      '( close_watchdog_timer_fd; exec ' + shlex.quote(sys.executable) +
                      ' -c ' + shlex.quote(payload) + ' "$saved" )\n' +
                      'close_watchdog_timer_fd\nprintf "parent7\\n" >&7\nprintf "parent10\\n" >&10\n')
            result = subprocess.run(["bash", "-c", driver], text=True, capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((root / "fd7").read_text(), "child7\nparent7\n")
            self.assertEqual((root / "fd10").read_text(), "child10\nparent10\n")
            self.assertFalse((root / ".watchdog-timer").exists())


class WatchdogTeardownCase(unittest.TestCase):
    """#1894: an early emulator exit must not leave a watchdog descendant behind.

    The wrapper runs in its own session so every process it forks shares one
    process group; after the wrapper exits, anything still in that group is a
    leaked descendant (the orphaned `sleep <timeout>` held the wrapper's
    stdout/stderr open, so a pipe reader waited the full timeout for EOF).
    """

    def _group_members(self, pgid: int) -> list[str]:
        out = subprocess.run(["ps", "-A", "-o", "pid=,pgid=,command="],
                             text=True, capture_output=True, check=True, timeout=60).stdout
        members = []
        for line in out.splitlines():
            fields = line.split(None, 2)
            if len(fields) >= 2 and fields[1] == str(pgid):
                members.append(line.strip())
        return members

    def _run(self, *, timeout: int, emulator_body: str, extra_env: dict | None = None,
             interrupt: bool = False, stalled_stderr: bool = False,
             slow_drain_sleep: bool = False):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            extra_env = dict(extra_env or {})
            # Logging shims for `sleep`, `dd`, and `python3 -I -S` (the boot-log
            # follower). calls.log records invocations so a test can assert what the
            # wrapper did (or never did) rather than infer it from timing.
            # - stalled_stderr: keeps stderr on a separate unread pipe so a follower
            #   writing > pipe-buffer bytes genuinely blocks in write(2) until the
            #   drain cap sends SIGTERM (the real stalled-reader failure mode).
            # - slow_drain_sleep: the drain's `sleep 0.1` costs 0.7 s, modelling a loaded
            #   host; a tick-counted cap would stretch to 20 x 0.7 s, a deadline would not.
            calls = root / "calls.log"
            real_sleep = shutil.which("sleep")
            real_dd = shutil.which("dd")
            real_python3 = shutil.which("python3")
            shim = root / "shim"
            shim.mkdir()
            (shim / "sleep").write_text(
                "#!/bin/sh\n"
                f"echo \"sleep $*\" >> {calls}\n"
                + (f"[ \"$1\" = 0.1 ] && {real_sleep} 0.6\n" if slow_drain_sleep else "")
                + f"exec {real_sleep} \"$@\"\n", encoding="utf-8")
            (shim / "dd").write_text(
                "#!/bin/sh\n"
                f"echo \"dd $*\" >> {calls}\n"
                + f"exec {real_dd} \"$@\"\n", encoding="utf-8")
            (shim / "python3").write_text(
                "#!/bin/sh\n"
                "case \"$1:$2:$3:$6\" in\n"
                f"    -I:-S:-c:*/.follow-until) echo \"follower-python\" >> {calls} ;;\n"
                "esac\n"
                f"exec {real_python3} \"$@\"\n", encoding="utf-8")
            for name in ("sleep", "dd", "python3"):
                (shim / name).chmod(0o755)
            extra_env["PATH"] = f"{shim}:{os.environ.get('PATH', '')}"
            exit_ts = root / "emulator.exit-ts"
            stderr_go = root / "stderr.go"
            emulator_body = (emulator_body.replace("@EXIT_TS@", repr(str(exit_ts)))
                             .replace("@CALLS@", repr(str(calls)))
                             .replace("@STDERR_GO@", repr(str(stderr_go))))
            prefs = root / "fixture.prefs"
            prefs.write_text("machine newworld\n", encoding="utf-8")
            emulator = root / "fake-emulator"
            ready = root / "emulator.ready"
            emulator.write_text(
                "#!/usr/bin/env python3\n"
                "import signal, time\n"
                f"print({BANNER!r}, flush=True)\n"
                f"open({str(ready)!r}, 'w').close()\n" + emulator_body,
                encoding="utf-8")
            emulator.chmod(0o755)
            started = time.monotonic()
            process = subprocess.Popen(
                [str(SLOT_BOOT), "--slot", "0", "--timeout", str(timeout),
                 "--grace", "2", "--binary", str(emulator), "--prefs", str(prefs)],
                text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE if stalled_stderr else subprocess.STDOUT,
                start_new_session=True,
                # A shell cannot trap a signal that was ignored when it started,
                # and a test launched from a background job inherits SIGINT
                # ignored. The wrapper then never ran on_signal, its watchdog
                # fired at the deadline and the interrupt case reported 124
                # (#2063). Give the wrapper the default a real caller has.
                preexec_fn=_default_sigint,
                env={**os.environ, "NS_SLOTS_ROOT": str(root / "slots"),
                     "NS_HOST_EXCLUSIVE_ROOT": str(root / "host-exclusive"),
                     "NS_SLOT_DUMP_GRACE": "2", **extra_env},
            )
            pgid = process.pid  # start_new_session: the wrapper leads its group
            # A leaked pipe holder would otherwise block the read below forever.
            # At HANG_S the whole fixture group is killed, EOF arrives, and the
            # PROMPT_S assertion fails instead of the suite hanging.
            hang_guard = threading.Timer(HANG_S, _killpg_quietly, (pgid,))
            hang_guard.daemon = True
            hang_guard.start()
            stalled_prefix = bytearray()
            stderr_watcher = None
            try:
                if stalled_stderr:
                    err_fd = process.stderr.fileno()
                    banner_bytes = BANNER.encode("utf-8")

                    def _watch_banner():
                        # Read just until the follower streams BANNER, then stop
                        # reading so the subsequent 2 MiB burst fills the pipe and
                        # genuinely blocks the follower in write(2).
                        deadline = time.monotonic() + 60
                        while time.monotonic() < deadline and len(stalled_prefix) < 4096:
                            r, _, _ = select.select([err_fd], [], [], 0.2)
                            if not r:
                                if process.poll() is not None:
                                    break
                                continue
                            chunk = os.read(err_fd, 1)
                            if not chunk:
                                break
                            stalled_prefix.extend(chunk)
                            if banner_bytes in stalled_prefix:
                                time.sleep(0.15)
                                stderr_go.write_text("go\n", encoding="utf-8")
                                return
                        stderr_go.write_text("eof\n", encoding="utf-8")

                    stderr_watcher = threading.Thread(target=_watch_banner, daemon=True)
                    stderr_watcher.start()
                if interrupt:
                    # Event-ordered: interrupt only once the emulator is running
                    # AND the watchdog has armed its TERM handler, so the teardown
                    # really has a watchdog to reap. Its timer is child-free. The old
                    # fixed 3 s sleep assumed both happened within 3 s, which a
                    # loaded host does not promise (#2063).
                    deadline = time.monotonic() + HANG_S
                    armed = False
                    while time.monotonic() < deadline and process.poll() is None:
                        armed = ready.exists() and bool(list(
                            (root / "slots").glob("slot*/runs/*/.watchdog-ready")))
                        if armed:
                            break
                        time.sleep(0.05)
                    self.assertTrue(armed, "emulator or watchdog timer never armed")
                    # Signal the exact wrapper PID only, as a Ctrl-C'd caller would.
                    os.kill(process.pid, signal.SIGINT)
                # Read to EOF exactly as a pipe consumer does; a leaked holder of
                # the write end keeps this blocked past the wrapper's own exit.
                stdout = process.stdout.read()
                eof_after = time.monotonic() - started
                eof_wall = time.time()
                process.wait(timeout=HANG_S)
                if stalled_stderr:
                    if stderr_watcher is not None:
                        stderr_watcher.join(10)
                    err_fd = process.stderr.fileno()
                    drained = bytearray(stalled_prefix)
                    while True:
                        chunk = os.read(err_fd, 65536)
                        if not chunk:
                            break
                        drained.extend(chunk)
                    self.stalled_stderr_bytes = len(drained)
                else:
                    self.stalled_stderr_bytes = None
                time.sleep(0.2)
                leaked = self._group_members(pgid)
            finally:
                hang_guard.cancel()
                _killpg_quietly(pgid)
                process.stdout.close()
                if process.stderr is not None:
                    process.stderr.close()
                process.wait(timeout=30)
            fields = {}
            lines = [line for line in stdout.splitlines() if line.startswith("SLOT=")]
            if lines:
                fields = dict(f.split("=", 1) for f in lines[-1].split() if "=" in f)
            sentinel = (Path(fields["LOG"]).parent / ".timeout-fired").is_dir() \
                if "LOG" in fields else None
            # Slot lock released: the wrapper removes lock/wrapper_pid on release.
            self.calls = calls.read_text(encoding="utf-8").splitlines() if calls.exists() else []
            self.exit_to_eof = (eof_wall - float(exit_ts.read_text())
                                if exit_ts.exists() else None)
            self.lock_left = [str(p) for p in root.rglob("wrapper_pid")]
            self.follow_marker = list(root.rglob(".follow-until"))
            return process.returncode, stdout, eof_after, leaked, sentinel

    def test_early_exit_reaches_eof_promptly_and_leaks_nothing(self):
        rc, stdout, eof_after, leaked, sentinel = self._run(
            timeout=WATCHDOG_S, emulator_body="time.sleep(1)\nraise SystemExit(0)\n")
        self.assertEqual(rc, 0, stdout)
        self.assertIn("TIMED_OUT=0", stdout)
        self.assertIn("EXIT=0", stdout)
        self.assertFalse(sentinel, "an early exit must not record timeout provenance")
        self.assertLess(eof_after, PROMPT_S,
                        f"stdout EOF took {eof_after:.1f}s under --timeout {WATCHDOG_S}")
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")

    def test_timeout_path_still_reports_124_with_sentinel_and_leaks_nothing(self):
        rc, stdout, eof_after, leaked, sentinel = self._run(
            timeout=1, emulator_body="while True:\n    time.sleep(1)\n")
        self.assertEqual(rc, 124, stdout)
        self.assertIn("TIMED_OUT=1", stdout)
        self.assertIn("EXIT=124", stdout)
        self.assertTrue(sentinel, "timeout provenance sentinel was not recorded")
        self.assertLess(eof_after, PROMPT_S)
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")

    def test_streamed_bootlog_follower_does_not_hold_the_pipe(self):
        """NS_SLOT_STREAM_BOOTLOG's follower writes to the caller's stderr; it must go too."""
        rc, stdout, eof_after, leaked, _ = self._run(
            timeout=WATCHDOG_S,
            emulator_body="time.sleep(1)\nprint('LAST-LINE-1', flush=True)\nraise SystemExit(0)\n",
            extra_env={"NS_SLOT_STREAM_BOOTLOG": "1"})
        self.assertEqual(rc, 0, stdout)
        # Asserted on drained output (#2965): the wrapper lets the follower finish
        # before stopping it, so the first and the last line must both be there.
        self.assertIn(BANNER, stdout, "the follower did not stream the boot log")
        self.assertIn("LAST-LINE-1", stdout, "the follower lost the log's last line")
        self.assertLess(eof_after, PROMPT_S,
                        f"stdout EOF took {eof_after:.1f}s under --timeout {WATCHDOG_S}")
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")

    def test_streamed_bootlog_keeps_the_last_line_of_an_instant_exit(self):
        """The emulator writes its final lines and exits at once: nothing may be lost.

        The follower used to be killed right after the emulator's exit, so lines written in
        the last moments could be missing from the stream (#2965). A burst larger than one
        read plus an unterminated final line also pins that the copy is byte-exact.
        """
        body = ("import sys\n"
                "for i in range(3000):\n"
                "    print('burst-line-%d' % i)\n"
                "sys.stdout.write('FINAL-UNTERMINATED'); sys.stdout.flush()\n"
                "raise SystemExit(0)\n")
        rc, stdout, eof_after, leaked, _ = self._run(
            timeout=WATCHDOG_S, emulator_body=body,
            extra_env={"NS_SLOT_STREAM_BOOTLOG": "1"})
        self.assertEqual(rc, 0, stdout)
        self.assertIn(BANNER, stdout)
        # Exactly once each (no duplicate from a re-read), and in order.
        self.assertEqual(stdout.count("burst-line-0\n"), 1)
        self.assertEqual(stdout.count("burst-line-2999\n"), 1)
        self.assertEqual(stdout.count("FINAL-UNTERMINATED"), 1)
        self.assertLess(stdout.index("burst-line-0\n"), stdout.index("burst-line-2999\n"))
        self.assertLess(stdout.index("burst-line-2999\n"), stdout.index("FINAL-UNTERMINATED"))
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")
        # The Python follower reads directly from its open FD with zero `dd` forks.
        copies = [c for c in self.calls if c.startswith("dd ")]
        self.assertEqual(copies, [], copies[:5])

    def test_stuck_follower_cannot_hold_teardown_or_the_lease(self):
        """A follower blocked writing to a stalled reader is stopped at the drain cap.

        The emulator writes 2 MiB while stderr is left unread, so the follower genuinely
        blocks inside write(2) on the full OS pipe buffer. The drain cap (2 s) sends
        SIGTERM, releasing teardown, the slot lock, and the stderr pipe.
        """
        payload_bytes = 2 * 1024 * 1024
        body = (f"import os, sys, time\n"
                f"sys.stdout.write('x' * {payload_bytes} + '\\n'); sys.stdout.flush()\n"
                f"deadline = time.time() + 60\n"
                f"while time.time() < deadline and not os.path.exists(@STDERR_GO@):\n"
                f"    time.sleep(0.02)\n"
                f"raise SystemExit(0)\n")
        rc, stdout, eof_after, leaked, _ = self._run(
            timeout=WATCHDOG_S, emulator_body=body,
            extra_env={"NS_SLOT_STREAM_BOOTLOG": "1"}, stalled_stderr=True)
        self.assertEqual(rc, 0, stdout)
        self.assertIn("EXIT=0", stdout)
        self.assertLess(eof_after, 60, f"teardown waited {eof_after:.1f}s for a stuck follower")
        self.assertEqual(self.lock_left, [], "slot lock was not released")
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")
        self.assertIsNotNone(self.stalled_stderr_bytes)
        self.assertGreater(self.stalled_stderr_bytes, 0, "follower never wrote to stderr")
        self.assertLess(self.stalled_stderr_bytes, payload_bytes,
                        "follower was not blocked on the stalled pipe")

    def test_drain_cap_is_a_deadline_not_a_tick_count(self):
        """On a slow host the drain still ends at ~2 s, not 20 ticks of the slow sleep.

        The drain's `sleep 0.1` is shimmed to cost 0.7 s while the follower is genuinely
        blocked on a full stderr pipe, so the drain runs to its cap. A deadline ends after
        about 2-3 s; counting 20 ticks would take 20 x 0.7 = 14 s or more. Measured from
        the emulator's own exit timestamp to the wrapper's EOF, so wrapper start-up under
        load is not counted.
        """
        payload_bytes = 2 * 1024 * 1024
        body = (f"import os, sys, time\n"
                f"sys.stdout.write('x' * {payload_bytes} + '\\n'); sys.stdout.flush()\n"
                f"deadline = time.time() + 60\n"
                f"while time.time() < deadline and not os.path.exists(@STDERR_GO@):\n"
                f"    time.sleep(0.02)\n"
                f"open(@EXIT_TS@, 'w').write(repr(time.time()))\n"
                f"raise SystemExit(0)\n")
        rc, stdout, eof_after, leaked, _ = self._run(
            timeout=WATCHDOG_S, emulator_body=body,
            extra_env={"NS_SLOT_STREAM_BOOTLOG": "1"}, stalled_stderr=True,
            slow_drain_sleep=True)
        self.assertEqual(rc, 0, stdout)
        self.assertIsNotNone(self.exit_to_eof)
        self.assertLess(self.exit_to_eof, 9, f"exit->EOF {self.exit_to_eof:.1f}s")
        self.assertTrue(any(c == "sleep 0.1" for c in self.calls),
                        "drain did not enter its cap poll loop (no stimulus)")
        self.assertLess(self.stalled_stderr_bytes, payload_bytes,
                        "follower was not blocked through the drain cap")
        self.assertEqual(self.lock_left, [], "slot lock was not released")
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")

    def test_drain_wake_does_not_abandon_a_copy_in_progress(self):
        """The drain's SIGUSR2 must not make the follower walk away from a blocked write.

        The follower starts streaming and blocks inside write(2) on the full stderr pipe
        before the emulator exits. The drain's SIGUSR2 must NOT abort the blocked write
        or make the follower exit prematurely; it remains blocked until the drain cap
        sends SIGTERM, then exits cleanly with zero leaked processes.
        """
        payload_bytes = 2 * 1024 * 1024
        body = (f"import os, sys, time\n"
                f"sys.stdout.write('w' * {payload_bytes} + '\\n'); sys.stdout.flush()\n"
                f"deadline = time.time() + 60\n"
                f"while time.time() < deadline and not os.path.exists(@STDERR_GO@):\n"
                f"    time.sleep(0.02)\n"
                f"open(@EXIT_TS@, 'w').write(repr(time.time()))\n"
                f"raise SystemExit(0)\n")
        rc, stdout, eof_after, leaked, _ = self._run(
            timeout=WATCHDOG_S, emulator_body=body,
            extra_env={"NS_SLOT_STREAM_BOOTLOG": "1"}, stalled_stderr=True)
        self.assertEqual(rc, 0, stdout)
        self.assertTrue(any(c == "sleep 0.1" for c in self.calls),
                        "drain exited immediately instead of waiting on the blocked copy")
        self.assertLess(self.stalled_stderr_bytes, payload_bytes,
                        "follower did not block on the full pipe")
        self.assertEqual(leaked, [], "the follower abandoned a running copy or leaked a child")
        self.assertIsNotNone(self.exit_to_eof)
        self.assertLess(self.exit_to_eof, 9, f"exit->EOF {self.exit_to_eof:.1f}s")
        self.assertEqual(self.lock_left, [], "slot lock was not released")

    def test_streaming_off_starts_no_follower_and_waits_for_nothing(self):
        """Streaming off: no follower process, no copier, no drain wait, checked directly.

        Every `sleep`, `dd`, and `python3 -I -S` invocation is logged by a shim. The
        follower (`python3 -I -S`), the drain's poll (0.1) and any drain-sized wait (2)
        would show up there; a positive control with streaming on proves the shim sees it.
        """
        body = "print('quiet-line', flush=True)\nraise SystemExit(0)\n"
        rc, stdout, eof_after, leaked, _ = self._run(timeout=WATCHDOG_S, emulator_body=body)
        self.assertEqual(rc, 0, stdout)
        self.assertNotIn("quiet-line", stdout, "the boot log was streamed without being asked")
        self.assertEqual(self.follow_marker, [], "drain ran with streaming off")
        off_calls = list(self.calls)
        follower_like = [c for c in off_calls
                         if c == "follower-python" or c.startswith("dd ")
                         or (c.startswith("sleep ") and c.split()[1] in ("0.1", "0.5", "2"))]
        self.assertEqual(follower_like, [], "follower or drain activity with streaming off")
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")
        # Positive control, in band: the same fixture with streaming on is seen by the shim.
        rc_on, stdout_on, _, _, _ = self._run(
            timeout=WATCHDOG_S, emulator_body=body,
            extra_env={"NS_SLOT_STREAM_BOOTLOG": "1"})
        self.assertEqual(rc_on, 0, stdout_on)
        self.assertIn("quiet-line", stdout_on)
        self.assertIn("follower-python", self.calls,
                      "shim did not observe the follower (control)")

    def test_interrupted_wrapper_leaves_no_watchdog(self):
        """on_signal exits 130 before the deadline; the watchdog must not outlive it."""
        rc, stdout, eof_after, leaked, sentinel = self._run(
            timeout=WATCHDOG_S, emulator_body="while True:\n    time.sleep(1)\n",
            interrupt=True)
        self.assertEqual(rc, 130, stdout)
        self.assertFalse(sentinel, "an interrupt must not record timeout provenance")
        self.assertLess(eof_after, PROMPT_S,
                        f"stdout EOF took {eof_after:.1f}s under --timeout {WATCHDOG_S}")
        self.assertEqual(leaked, [], "wrapper left descendants in its process group")


class FollowerSignalStormCase(unittest.TestCase):
    """The follower must survive rapid SIGUSR2 bursts at any point in its loop (#3085).

    The former Bash follower had two fatal signal bugs:
    1. On macOS /bin/bash 3.2.57 (arm64e), wait_builtin increments interrupt_immediately
       before calling _sigsetjmp(wait_intr_buf, 1); an async SIGUSR2 entering trap_handler
       invokes siglongjmp(wait_intr_buf, 1) onto a stale/half-written buffer -> SIGBUS
       (RC=138), triggered reliably during quiet-interval wake storms (#3085).
    2. On Linux bash 5.2, a trap firing while parsing $(...) exited 2 mid-drain.
    Both tests extract the real follow_bootlog() from ss-slot-boot.sh and verify clean
    RC=0 exit, direct-exec PID visibility, and byte-exact output under SIGUSR2 storms.
    """

    STORM_S = 4.0

    def _follower_source(self) -> str:
        text = SLOT_BOOT.read_text(encoding="utf-8")
        start = text.index("FOLLOW_POLL_S=0.5\n")
        body = text.index("follow_bootlog() {", start)
        end = text.index("\n}\n", body) + 3
        return text[start:end]

    def test_follower_survives_a_wake_storm_and_copies_every_byte(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            log, stop, out = root / "boot.log", root / "stop", root / "streamed"
            pid_file = root / "follower.pid"
            log.write_bytes(b"")
            driver = root / "driver.sh"
            driver.write_text(
                "set -euo pipefail\n" + self._follower_source() +
                "FOLLOW_POLL_S=0.01\n"
                "trap '' USR2\n"
                f"( follow_bootlog {str(log)!r} {str(stop)!r} ) > {str(out)!r} 2>/dev/null &\n"
                "f=$!\n"
                "trap - USR2\n"
                f"echo $f > {str(pid_file)!r}\n"
                "rc=0; wait $f || rc=$?\n"
                "echo FOLLOWER-RC=$rc\n", encoding="utf-8")
            proc = subprocess.Popen(["bash", str(driver)], stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True,
                                    start_new_session=True)
            try:
                deadline = time.monotonic() + 30
                while not pid_file.exists() or not pid_file.read_text().strip():
                    self.assertLess(time.monotonic(), deadline, "follower never started")
                    time.sleep(0.01)
                follower = int(pid_file.read_text())
                written = bytearray()
                signals = 0
                end = time.monotonic() + self.STORM_S
                n = 0
                with open(log, "ab", buffering=0) as sink:
                    while time.monotonic() < end and proc.poll() is None:
                        line = f"storm-line-{n}\n".encode()
                        sink.write(line)
                        written += line
                        n += 1
                        try:
                            os.kill(follower, signal.SIGUSR2)
                            signals += 1
                        except ProcessLookupError:
                            break
                        if n % 8 == 0:  # the log grows; the wakes keep coming
                            time.sleep(0.001)
                    sink.write(b"STORM-LAST")
                    written += b"STORM-LAST"
                # The drain's order: final size in the stop file first, then the wake.
                (root / "stop.tmp").write_text(f"{len(written)}\n")
                os.replace(root / "stop.tmp", stop)
                try:
                    os.kill(follower, signal.SIGUSR2)
                except ProcessLookupError:
                    pass
                output, _ = proc.communicate(timeout=60)
            finally:
                _killpg_quietly(proc.pid)
            self.assertGreater(signals, 100, "the storm never reached the follower")
            self.assertIn("FOLLOWER-RC=0", output,
                          f"follower died under {signals} wakes: {output[-300:]}")
            self.assertEqual(out.read_bytes(), bytes(written),
                             "the streamed copy is not byte-exact")

    def test_follower_survives_quiet_interval_wake_storm_and_execs_directly(self):
        """Regression for #3085: rapid SIGUSR2 bursts across quiet poll intervals.

        Unlike continuous writes (where the old Bash loop stayed in dd with USR2 ignored),
        quiet intervals between appends hammered the Bash 3.2 trap-USR2 + wait window and
        crashed with SIGBUS (RC=138). Also verifies follow_bootlog execs python3 directly
        so the follower PID receives signals with no intermediate bash parent.
        """
        follower_src = self._follower_source()
        for cycle in range(5):
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                log, stop, out = root / "boot.log", root / "stop", root / "streamed"
                pid_file = root / "follower.pid"
                log.write_bytes(f"cycle-{cycle}-init\n".encode())
                written = bytearray(log.read_bytes())
                driver = root / "driver.sh"
                driver.write_text(
                    "set -euo pipefail\n" + follower_src +
                    "FOLLOW_POLL_S=0.05\n"
                    "trap '' USR2\n"
                    f"( follow_bootlog {str(log)!r} {str(stop)!r} ) > {str(out)!r} 2>&1 &\n"
                    "f=$!\n"
                    "trap - USR2\n"
                    f"echo $f > {str(pid_file)!r}\n"
                    "rc=0; wait $f || rc=$?\n"
                    "echo FOLLOWER-RC=$rc\n", encoding="utf-8")
                proc = subprocess.Popen(["/bin/bash", str(driver)], stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True,
                                        start_new_session=True)
                try:
                    deadline = time.monotonic() + 30
                    while (not pid_file.exists() or not pid_file.read_text().strip()):
                        self.assertLess(time.monotonic(), deadline, "follower never started")
                        self.assertIsNone(proc.poll(), "driver exited before publishing PID")
                        time.sleep(0.005)
                    follower = int(pid_file.read_text())
                    # Verify direct exec on the first cycle: follower PID is python, not bash.
                    if cycle == 0:
                        cmd = ""
                        exec_deadline = time.monotonic() + 10
                        while time.monotonic() < exec_deadline:
                            cmd = subprocess.run(
                                ["ps", "-o", "command=", "-p", str(follower)],
                                text=True, capture_output=True, timeout=60).stdout.strip()
                            if "python" in cmd.lower():
                                break
                            time.sleep(0.01)
                        self.assertIn("python", cmd.lower(),
                                      f"follower PID {follower} did not exec python3: {cmd!r}")
                    signals = 0
                    end = time.monotonic() + 0.8
                    n = 0
                    with open(log, "ab", buffering=0) as sink:
                        while time.monotonic() < end and proc.poll() is None:
                            try:
                                os.kill(follower, signal.SIGUSR2)
                                signals += 1
                            except ProcessLookupError:
                                break
                            if signals % 150 == 0:
                                line = f"quiet-burst-{cycle}-{n}\n".encode()
                                sink.write(line)
                                written += line
                                n += 1
                            if signals % 20 == 0:
                                time.sleep(0.0005)
                        tail = f"QUIET-END-{cycle}".encode()
                        sink.write(tail)
                        written += tail
                    (root / "stop.tmp").write_text(f"{len(written)}\n")
                    os.replace(root / "stop.tmp", stop)
                    for _ in range(5):
                        try:
                            os.kill(follower, signal.SIGUSR2)
                        except ProcessLookupError:
                            break
                    output, _ = proc.communicate(timeout=30)
                finally:
                    _killpg_quietly(proc.pid)
                self.assertGreater(signals, 200,
                                   f"cycle {cycle}: storm never reached follower ({signals})")
                self.assertIn("FOLLOWER-RC=0", output,
                              f"cycle {cycle}: follower died under {signals} wakes: {output[-300:]}")
                self.assertEqual(out.read_bytes(), bytes(written),
                                 f"cycle {cycle}: streamed copy is not byte-exact")


class FollowerDirectCase(unittest.TestCase):
    """The real follow_bootlog() function, extracted from ss-slot-boot.sh, driven directly.

    Logging shims stand in for `dd`, `wc`, `cat` and `sleep` to verify zero external
    commands are forked by the Python follower. The follower's stdout is a pipe this test
    reads (or holds unread to exercise real kernel pipe backpressure), matching stderr in
    a real run.
    """

    def _start(self, root: Path, *, poll_s: str, start_reader: bool = True):
        calls = root / "calls.log"
        shim = root / "shim"
        shim.mkdir()
        real = {name: shutil.which(name) for name in ("dd", "wc", "cat", "sleep")}
        for name, path in real.items():
            (shim / name).write_text(
                f"#!/bin/sh\necho \"{name} $$ $*\" >> {calls}\nexec {path} \"$@\"\n",
                encoding="utf-8")
            (shim / name).chmod(0o755)
        log, stop = root / "boot.log", root / "stop"
        pid_file, rc_file = root / "follower.pid", root / "follower.rc"
        source = SLOT_BOOT.read_text(encoding="utf-8")
        start = source.index("FOLLOW_POLL_S=0.5\n")
        end = source.index("\n}\n", source.index("follow_bootlog() {", start)) + 3
        driver = root / "driver.sh"
        driver.write_text(
            "set -euo pipefail\n" + source[start:end] +
            f"FOLLOW_POLL_S={poll_s}\n"
            "trap '' USR2\n"
            f"( follow_bootlog {str(log)!r} {str(stop)!r} ) &\n"
            "f=$!\n"
            "trap - USR2\n"
            f"echo $f > {str(pid_file) + '.tmp'!r} && mv {str(pid_file) + '.tmp'!r} {str(pid_file)!r}\n"
            "rc=0; wait $f || rc=$?\n"
            f"echo $rc > {str(rc_file) + '.tmp'!r} && mv {str(rc_file) + '.tmp'!r} {str(rc_file)!r}\n", encoding="utf-8")
        proc = subprocess.Popen(
            ["bash", str(driver)], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            start_new_session=True,
            env={**os.environ, "PATH": f"{shim}:{os.environ.get('PATH', '')}"})
        def cleanup():
            try:  # the group may already be gone; macOS then answers EPERM, not ESRCH
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
            proc.stdout.close()
            proc.wait(timeout=30)
        self.addCleanup(cleanup)
        chunks: list[bytes] = []
        reader = None
        if start_reader:
            reader = threading.Thread(target=lambda: chunks.append(proc.stdout.read()), daemon=True)
            reader.start()
        return calls, log, stop, pid_file, rc_file, proc, reader, chunks

    @staticmethod
    def _wait_for(predicate, timeout: float) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if predicate():
                return True
            time.sleep(0.02)
        return predicate()

    @staticmethod
    def _lines(calls: Path) -> list[str]:
        return calls.read_text(encoding="utf-8").splitlines() if calls.exists() else []

    def test_term_mid_copy_kills_the_copier_and_releases_the_pipe(self):
        """TERM while blocked on a full pipe exits 0 promptly and releases stdout EOF.

        This is the drain's cap path. Leaving proc.stdout unread with a 2 MiB log forces
        the follower to block inside os.write(1, ...). SIGTERM must interrupt that write
        immediately (not be retried by PEP 475), exit 0, and release the pipe.
        """
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            calls, log, stop, pid_file, rc_file, proc, _, chunks = self._start(
                root, poll_s="0.05", start_reader=False)
            payload = b"T" * (2 * 1024 * 1024) + b"\n"
            log.write_bytes(payload)
            self.assertTrue(self._wait_for(
                lambda: pid_file.exists() and bool(pid_file.read_text().strip()), 30),
                "follower never published its PID")
            follower = int(pid_file.read_text())
            out_fd = proc.stdout.fileno()
            r, _, _ = select.select([out_fd], [], [], 30)
            self.assertTrue(r, "the follower never wrote to stdout (no stimulus)")
            time.sleep(0.1)  # allow write(2) to fill the OS pipe buffer and block
            self.assertFalse(rc_file.exists(), "follower exited before TERM")
            os.kill(follower, signal.SIGTERM)
            self.assertTrue(self._wait_for(
                lambda: rc_file.exists() and bool(rc_file.read_text().strip()), 10),
                            "the follower did not exit within 10 s of TERM")
            self.assertEqual(rc_file.read_text().strip(), "0")
            with self.assertRaises(ProcessLookupError, msg="follower survived TERM"):
                os.kill(follower, 0)
            reader = threading.Thread(target=lambda: chunks.append(proc.stdout.read()), daemon=True)
            reader.start()
            reader.join(10)
            self.assertFalse(reader.is_alive(),
                             "the pipe was still held 10 s after the follower exited")
            received = b"".join(chunks)
            self.assertGreater(len(received), 0, "follower never wrote any bytes")
            self.assertLess(len(received), len(payload),
                            "follower finished copying instead of blocking on full pipe")
            self.assertEqual(self._lines(calls), [],
                             f"follower unexpectedly forked external commands: {self._lines(calls)}")

    def test_usr2_mid_copy_does_not_abandon_blocked_write_and_copies_every_byte(self):
        """SIGUSR2 arriving during a blocked pipe write must not drop bytes or exit early."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            calls, log, stop, pid_file, rc_file, proc, _, chunks = self._start(
                root, poll_s="30", start_reader=False)
            payload = (b"U" * 1023 + b"\n") * 2048  # 2 MiB
            log.write_bytes(payload)
            self.assertTrue(self._wait_for(
                lambda: pid_file.exists() and bool(pid_file.read_text().strip()), 30),
                "follower never published its PID")
            follower = int(pid_file.read_text())
            out_fd = proc.stdout.fileno()
            r, _, _ = select.select([out_fd], [], [], 30)
            self.assertTrue(r, "the follower never started writing (no stimulus)")
            time.sleep(0.1)
            (root / "stop.tmp").write_text(f"{len(payload)}\n")
            os.replace(root / "stop.tmp", stop)
            for _ in range(20):
                os.kill(follower, signal.SIGUSR2)
            time.sleep(0.2)
            self.assertFalse(rc_file.exists(),
                             "SIGUSR2 caused the follower to abandon a blocked write")
            reader = threading.Thread(target=lambda: chunks.append(proc.stdout.read()), daemon=True)
            reader.start()
            self.assertTrue(self._wait_for(
                lambda: rc_file.exists() and bool(rc_file.read_text().strip()), 20),
                            "follower did not finish after reader resumed")
            self.assertEqual(rc_file.read_text().strip(), "0")
            reader.join(10)
            self.assertFalse(reader.is_alive(), "pipe did not reach EOF")
            self.assertEqual(b"".join(chunks), payload,
                             "bytes were lost or duplicated across SIGUSR2 during blocked write")
            self.assertEqual(self._lines(calls), [])

    def test_catch_up_after_the_stop_runs_no_wc_or_cat(self):
        """SIGUSR2 wakes a long poll immediately and catches up with zero external forks.

        The follower sleeps on a 30 s poll; once `head\\n` arrives on stdout we know it has
        entered its poll wait. Appending the tail, writing the stop file, and sending
        SIGUSR2 must wake it immediately, copy every byte, exit 0, and fork zero commands.
        """
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            calls, log, stop, pid_file, rc_file, proc, _, chunks = self._start(
                root, poll_s="30", start_reader=False)
            log.write_bytes(b"head\n")
            out_fd = proc.stdout.fileno()
            head = bytearray()
            deadline = time.monotonic() + 30
            while head != b"head\n" and time.monotonic() < deadline:
                r, _, _ = select.select([out_fd], [], [], 0.2)
                if r:
                    part = os.read(out_fd, 5 - len(head))
                    if not part:
                        break
                    head.extend(part)
            self.assertEqual(bytes(head), b"head\n", "follower never streamed initial head")
            time.sleep(0.05)  # allow follower to enter its 30 s select wait
            reader = threading.Thread(target=lambda: chunks.append(proc.stdout.read()), daemon=True)
            reader.start()
            with open(log, "ab") as sink:
                sink.write(b"the tail that the drain must not lose\n")
            size = log.stat().st_size
            (root / "stop.tmp").write_text(f"{size}\n")
            os.replace(root / "stop.tmp", stop)
            woke_at = time.monotonic()
            os.kill(int(pid_file.read_text()), signal.SIGUSR2)
            self.assertTrue(self._wait_for(
                lambda: rc_file.exists() and bool(rc_file.read_text().strip()), 10),
                            "SIGUSR2 did not wake the 30 s poll sleep promptly")
            self.assertLess(time.monotonic() - woke_at, 10,
                            "follower waited for the 30 s poll instead of waking on SIGUSR2")
            self.assertEqual(rc_file.read_text().strip(), "0")
            reader.join(10)
            self.assertEqual(bytes(head) + b"".join(chunks), log.read_bytes(),
                             "the copy is not byte-exact")
            self.assertEqual(self._lines(calls), [],
                             f"follower forked external commands: {self._lines(calls)}")

    def test_owner_exit_stops_follower_cleanly(self):
        """If the owner wrapper disappears (e.g. SIGKILL), the follower exits and closes stdout."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _, log, _, pid_file, _, proc, _, chunks = self._start(
                root, poll_s="0.05", start_reader=False)
            expected = b"owner-exit-line\n"
            log.write_bytes(expected)
            self.assertTrue(self._wait_for(
                lambda: pid_file.exists() and bool(pid_file.read_text().strip()), 30),
                "follower never published its PID")
            follower = int(pid_file.read_text())
            out_fd = proc.stdout.fileno()
            seen = bytearray()
            deadline = time.monotonic() + 30
            while seen != expected and time.monotonic() < deadline:
                r, _, _ = select.select([out_fd], [], [], 0.2)
                if r:
                    part = os.read(out_fd, len(expected) - len(seen))
                    if not part:
                        break
                    seen.extend(part)
            self.assertEqual(bytes(seen), expected,
                             "follower did not stream owner-exit-line before owner exit")
            self.assertIsNone(proc.poll(), "owner exited prematurely")
            self.assertTrue(self._pid_alive(follower),
                            "follower was not alive before owner exit")
            reader = threading.Thread(target=lambda: chunks.append(proc.stdout.read()), daemon=True)
            reader.start()
            os.kill(proc.pid, signal.SIGKILL)
            proc.wait(timeout=10)
            reader.join(10)
            self.assertFalse(reader.is_alive(),
                             "follower kept stdout open after owner exited")
            self.assertTrue(self._wait_for(
                lambda: not self._pid_alive(follower), 10),
                "follower stayed alive after owner exited")

    @staticmethod
    def _pid_alive(pid: int) -> bool:
        try:
            os.kill(pid, 0)
            return True
        except ProcessLookupError:
            return False


if __name__ == "__main__":
    unittest.main()
