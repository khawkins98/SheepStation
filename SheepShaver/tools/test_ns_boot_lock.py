#!/usr/bin/env python3
"""ns-boot-lock.sh: shared/exclusive boot admission (parallel outcome-only boots).

Every test runs against private temp roots, never the real /tmp/ns-boot-lock."""
import os
import json
import re
import select
import shlex
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from ns_lease_reclaim import QEMU_NAME

TOOL = Path(__file__).resolve().parent / "ns-boot-lock.sh"

# HANG BOUND, not an assertion: it only turns a stuck child into a failure instead of a
# hung suite. Every ns-boot-lock.sh admission round spawns python3 (strict_mkdir), ps
# (classify, reclaim) and sleep several times, and its --wait deadline is only checked
# once per round, so a loaded or spawn-slow CI host stretches a `--wait 1` refusal far
# past 10 s (CI run 43529736674, runner actions-runner-2: both false-success tests
# timed out at 10 s with private roots, so it was latency, not lock contention; run
# 47343559330 stretched 15 virtual polling rounds past 60 s). Match test_slot_boot_dry_run.py.
HANG_S = 120

# ADMISSION BOUND for tests whose claim is "every starter is eventually admitted" and whose
# exclusivity witness is not wall time (the `peak` overlap count, the `stopped` re-verify count,
# or the run/no-run marker). Technical: the tool's --wait is a wall-clock deadline, and on the
# Contabo Linux runner one admission was measured at waited_s=14 against a 10 s bound, a 30 s
# CLI wait expired while the first reclaimer's payload still ran, and a 3 s bound expired
# before a 2 s grace could start (CI runs 46671581311, 46690473031, 46693850016, attempt 1;
# #3597). Plain terms: a short --wait made "the runner was slow" fail exactly like "the lock
# refused a starter". 120 s is about 4x the worst measured stretch. What it does NOT relax:
# a double admission still fails on `peak`/`stopped`; a starter that dies with a non-76 status
# still fails at once; a starter that is never admitted (or a slot held by a future dead-since
# record, an hour away) still fails, only after ADMIT_S instead of seconds. Tests that assert
# a REFUSAL (76/3) keep their short bounds: load only delays a refusal, it cannot turn one
# into an admission. Hang bounds that wait for these starters use ADMIT_S + HANG_S.
ADMIT_S = 120


class BootLock(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = Path(self.tmp.name)
        self.env = {**os.environ,
                    "NS_BOOT_LOCK_ROOT": str(t / "lock"),
                    "NS_BOOT_SHARED_ROOT": str(t / "shared"),
                    "NS_HOST_EXCLUSIVE_ROOT": str(t / "hostx"),
                    "NS_BOOT_LOCK_RECLAIMS": str(t / "reclaims"),
                    "NS_BOOT_SHARED_MAX": "3",
                    "NS_BOOT_LOCK_GRACE_S": "0",
                    "NS_BOOT_LOCK_POLL_S": "0.2",
                    # --measurement now drains gate runs: never the host's real gate lock.
                    "NS_GATES_LOCK_ROOT": str(t / "gates"),
                    "NS_MEASUREMENT_RECEIPTS": str(t / "receipts")}
        self.t = t
        self.procs = []

    def tearDown(self):
        for p in self.procs:
            if p.poll() is None:
                p.kill()
            p.wait(timeout=30)
            for stream in (p.stdin, p.stdout, p.stderr):
                if stream is not None and not stream.closed:
                    stream.close()
        self.tmp.cleanup()

    def start(self, mode, cmd, *extra, stdin=None):
        p = subprocess.Popen([str(TOOL), mode, *extra, "--", "bash", "-c", cmd],
                             env=self.env, text=True, stdin=stdin,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.procs.append(p)
        return p

    def wait_for(self, path, timeout=HANG_S):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if Path(path).exists():
                return True
            time.sleep(0.05)
        return False

    def wait_announced(self, p):
        """Block until the tool says it is queueing, so a "has not run yet" check is made
        AFTER it reached its contended decision (ORDER evidence). A fixed sleep proved
        nothing on a loaded host: the tool might not even have started. EOF means it
        exited without queueing, which is the failure these callers look for."""
        ready, _, _ = select.select([p.stderr], [], [], HANG_S)
        self.assertTrue(ready, "the tool never reported queueing")
        line = p.stderr.readline()
        self.assertIn("waiting for", line, "the tool did not queue; it exited or ran")

    def test_admission_ignores_caller_python_import_shadows(self):
        shadow = self.t / "shadow"
        shadow.mkdir()
        marker = self.t / "shadow-executed"
        (shadow / "json.py").write_text(f"open({str(marker)!r}, 'w').write('executed')\n")
        result = subprocess.run([str(TOOL), "shared", "--wait", "2", "--", "bash", "-c", "pwd"],
                                cwd=shadow, env={**self.env, "PYTHONPATH": str(shadow)},
                                text=True, capture_output=True,
                                timeout=HANG_S)
        self.assertFalse(marker.exists(), "caller directory module ran during admission")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(Path(result.stdout.strip()).resolve(), shadow.resolve())

    def test_three_shared_run_together_and_a_fourth_waits(self):
        # Keep all three tokens live until the fourth reports it is waiting.
        # A timed holder can exit on a slow CI host before the cap is tested.
        holders = [self.start("shared", f"touch {self.t}/in{i}; read -r _",
                              stdin=subprocess.PIPE) for i in range(3)]
        try:
            for i, holder in enumerate(holders):
                self.assertTrue(self.wait_for(self.t / f"in{i}"),
                                f"shared holder {i} never ran")
                self.assertIsNone(holder.poll(), f"shared holder {i} exited early")
            fourth = self.start("shared", f"touch {self.t}/in3")
            ready, _, _ = select.select([fourth.stderr], [], [], HANG_S)
            self.assertTrue(ready, "the 4th shared boot never attempted admission")
            self.assertIn("waiting for a shared boot token", fourth.stderr.readline())
            self.assertFalse((self.t / "in3").exists(), "a 4th shared boot ran beyond the cap")
            holders[0].stdin.write("\n")
            holders[0].stdin.close()
            self.assertEqual(holders[0].wait(HANG_S), 0)
            self.assertTrue(self.wait_for(self.t / "in3"), "the 4th never ran after a release")
            for holder in holders[1:]:
                self.assertIsNone(holder.poll(), "another shared holder exited before the 4th ran")
            self.assertEqual(fourth.wait(HANG_S), 0)
        finally:
            # EOF releases every holder even when an assertion fails; bound cleanup too.
            for holder in holders:
                if not holder.stdin.closed:
                    holder.stdin.close()
                try:
                    holder.wait(HANG_S)
                except subprocess.TimeoutExpired:
                    holder.kill()
                    holder.wait(HANG_S)

    def _mkdir_with_false_existing_success(self):
        # Model the losing concurrent uutils mkdir's exit-zero contract (#2356),
        # without requiring that toolchain or a race on the local test machine.
        bindir = self.t / "bin"
        bindir.mkdir()
        real_mkdir = shutil.which("mkdir")
        mkdir = bindir / "mkdir"
        mkdir.write_text("#!/bin/sh\n"
                         "if [ \"$#\" = 1 ] && [ -d \"$1\" ]; then exit 0; fi\n"
                         f"exec {shlex.quote(real_mkdir)} \"$@\"\n")
        mkdir.chmod(0o755)
        self.env["PATH"] = str(bindir) + os.pathsep + self.env["PATH"]
        self.env["NS_BOOT_ADMITTED"] = ""

    def test_false_success_mkdir_cannot_overwrite_live_shared_owners(self):
        self._mkdir_with_false_existing_success()
        owners = []
        for k in range(3):
            token = self.t / "shared" / f"token{k}"
            token.mkdir(parents=True)
            owner = token / "owner"
            owner.write_text(f"pid={os.getpid()}\npurpose=held-{k}\nmode=shared\n")
            owners.append((owner, owner.read_text()))
        fourth = self.start("shared", f"touch {self.t}/ran", "--wait", "1")
        self.assertEqual(fourth.wait(HANG_S), 3, fourth.stderr.read())
        self.assertFalse((self.t / "ran").exists())
        for owner, expected in owners:
            self.assertEqual(owner.read_text(), expected)

    def test_false_success_mkdir_cannot_overwrite_live_exclusive_owner(self):
        self._mkdir_with_false_existing_success()
        lock = self.t / "lock"
        lock.mkdir()
        owner = lock / "owner"
        # A sibling is live but not our launcher's ancestor (which legitimately
        # inherits an exclusive admission rather than competing for it).
        foreign = subprocess.Popen(["sleep", "300"])
        self.procs.append(foreign)
        expected = f"pid={foreign.pid}\npurpose=held\nmode=exclusive\n"
        owner.write_text(expected)
        other = self.start("exclusive", f"touch {self.t}/ran", "--wait", "1")
        self.assertEqual(other.wait(HANG_S), 3, other.stderr.read())
        self.assertFalse((self.t / "ran").exists())
        self.assertEqual(owner.read_text(), expected)

    def test_non_contention_directory_error_refuses_both_modes(self):
        # An ENOTDIR is a broken admission path, not a held token to poll forever.
        blocker = self.t / "not-a-directory"
        blocker.write_text("retain me")
        self.env["NS_BOOT_SHARED_ROOT"] = str(blocker / "shared")
        self.env["NS_BOOT_LOCK_ROOT"] = str(blocker / "exclusive")
        self.env["NS_BOOT_ADMITTED"] = ""
        for mode in ("shared", "exclusive"):
            with self.subTest(mode=mode):
                proc = self.start(mode, f"touch {self.t}/ran-{mode}", "--wait", "60")
                status = proc.wait(HANG_S)
                error = proc.stderr.read()
                self.assertEqual(status, 2, error)
                self.assertIn("refusing lock root", error)
                self.assertNotIn("waiting for", error)
                self.assertFalse((self.t / f"ran-{mode}").exists())
        self.assertEqual(blocker.read_text(), "retain me")

    def test_missing_python_refuses_both_modes_without_claiming(self):
        bindir = self.t / "no-python"
        bindir.mkdir()
        for name in ("bash", "sed", "head"):
            (bindir / name).symlink_to(shutil.which(name))
        self.env["PATH"] = str(bindir)
        self.env["NS_BOOT_ADMITTED"] = ""
        for mode in ("shared", "exclusive"):
            with self.subTest(mode=mode):
                proc = self.start(mode, "exit 0")
                self.assertEqual(proc.wait(HANG_S), 2)
                self.assertIn("Python 3 is required for atomic boot admission", proc.stderr.read())
                self.assertFalse((self.t / "lock").exists())
                self.assertFalse((self.t / "shared").exists())

    def test_broken_python_is_not_mistaken_for_directory_contention(self):
        bindir = self.t / "broken-python"
        bindir.mkdir()
        python = bindir / "python3"
        python.write_text("#!/bin/sh\necho 'fixture Python startup failure' >&2\nexit 1\n")
        python.chmod(0o755)
        self.env["PATH"] = str(bindir) + os.pathsep + self.env["PATH"]
        self.env["NS_BOOT_ADMITTED"] = ""
        for mode in ("shared", "exclusive"):
            with self.subTest(mode=mode):
                proc = self.start(mode, f"touch {self.t}/ran-{mode}", "--wait", "60")
                self.assertEqual(proc.wait(HANG_S), 2)
                error = proc.stderr.read()
                self.assertIn("fixture Python startup failure", error)
                self.assertIn("root bootstrap failed", error)
                self.assertNotIn("waiting for", error)
                self.assertFalse((self.t / f"ran-{mode}").exists())
                self.assertFalse((self.t / "lock").exists())
                self.assertFalse(any((self.t / "shared").glob("token*")))

    def test_owner_publication_failure_refuses_and_releases_own_claim(self):
        source = TOOL.read_text()
        anchor = 'def write_record(d, name, data):\n'
        self.assertEqual(source.count(anchor), 1)
        tool = self.t / "publication-failure-tool"
        tool.write_text(source.replace(anchor, anchor +
                        '    if name == "owner": os.mkdir("owner", dir_fd=d)\n'))
        tool.chmod(0o755)
        self.env["NS_BOOT_ADMITTED"] = ""
        for mode in ("shared", "exclusive"):
            with self.subTest(mode=mode):
                proc = subprocess.Popen([str(tool), mode, "--wait", "60", "--", "touch", str(self.t / f"ran-{mode}")],
                                        env=self.env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                self.procs.append(proc)
                self.assertEqual(proc.wait(HANG_S), 2)
                self.assertIn(f"cannot publish {mode}", proc.stderr.read())
                self.assertFalse((self.t / f"ran-{mode}").exists())
                self.assertFalse((self.t / "lock").exists())
                self.assertFalse(any((self.t / "shared").glob("token*")))

    def test_exclusive_waits_for_shared_to_drain(self):
        self.start("shared", f"touch {self.t}/s; sleep 2; touch {self.t}/s_done")
        self.assertTrue(self.wait_for(self.t / "s"))
        ex = self.start("exclusive", f"test -e {self.t}/s_done && touch {self.t}/x_ok")
        self.assertEqual(ex.wait(HANG_S), 0)
        self.assertTrue((self.t / "x_ok").exists(), "exclusive ran while a shared boot was live")

    def test_shared_waits_while_exclusive_is_held(self):
        self.start("exclusive", f"touch {self.t}/x; sleep 2; touch {self.t}/x_done")
        self.assertTrue(self.wait_for(self.t / "x"))
        sh = self.start("shared", f"test -e {self.t}/x_done && touch {self.t}/s_ok")
        self.assertEqual(sh.wait(HANG_S), 0)
        self.assertTrue((self.t / "s_ok").exists(), "shared ran while exclusive was held")

    def test_shared_waits_for_the_machine_wide_benchmark_lease(self):
        (self.t / "hostx" / "lock").mkdir(parents=True)
        sh = self.start("shared", f"touch {self.t}/ran")
        self.wait_announced(sh)
        self.assertFalse((self.t / "ran").exists())
        (self.t / "hostx" / "lock").rmdir()
        self.assertEqual(sh.wait(HANG_S), 0)
        self.assertTrue((self.t / "ran").exists())

    def _dead_hostx_lease(self):
        lock = self.t / "hostx" / "lock"
        lock.mkdir(parents=True)
        (lock / "owner_pid").write_text("999999\n")
        (lock / "token").write_text("slot-boot-999999-x\n")
        return lock

    def test_dead_host_lease_is_reclaimed_when_no_emulator_runs(self):
        # #2307: a leaked machine-wide lease (dead owner_pid) used to block every
        # admission until a slot-wrapper waiter happened by. Same rule as ss-slot-boot.sh.
        lock = self._dead_hostx_lease()
        self.env["NS_HOST_EXCLUSIVE_PGREP_NAME"] = "ns-no-such-emulator-2307"
        self.env["NS_HOST_EXCLUSIVE_PGREP_QEMU"] = "ns-no-such-qemu-2307"
        for mode in ("shared", "exclusive"):
            if not lock.exists():
                lock = self._dead_hostx_lease()
            p = self.start(mode, f"touch {self.t}/ran-{mode}")
            self.assertEqual(p.wait(HANG_S), 0, p.stderr.read())
            self.assertTrue((self.t / f"ran-{mode}").exists())
            self.assertFalse(lock.exists())
        self.assertEqual((self.t / "reclaims").read_text().count("state=HOSTX-DEAD-OWNER"), 2)

    def _named_process(self, name, *, mention=None):
        """Start `bash -c sleep` that is visible to `pgrep -x NAME` (exec'd through a
        symlink called NAME: Linux comm and macOS argv[0] basename both carry it), or,
        with mention=, an ordinary bash whose ARGUMENTS merely contain that text."""
        if mention is None:
            link = self.t / name
            link.symlink_to(shutil.which("bash"))
            argv, exe = [name, "-c", "sleep 301; exit 0"], str(link)
        else:
            argv, exe = ["bash", "-c", f"sleep 301; exit 0 # {mention} --rig"], None
        # Own session, killed as a group: tearDown's p.kill() reaches only bash, and an
        # orphaned `sleep 301` would hold the caller's stdout open (a piped run hangs).
        p = subprocess.Popen(argv, executable=exe, start_new_session=True)
        self.procs.append(p)

        def kill_group():
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        self.addCleanup(kill_group)
        deadline = time.monotonic() + HANG_S
        # Linux comm keeps 15 chars; macOS keeps the whole argv[0] basename.
        probe = (["pgrep", "-x", re.escape(name[:15]) + ".*"] if mention is None
                 else ["pgrep", "-f", mention])
        while str(p.pid) not in subprocess.run(probe, capture_output=True,
                                               text=True, timeout=120).stdout.split():
            self.assertLess(time.monotonic(), deadline, "fixture never visible")
            time.sleep(0.05)
        self.assertIsNone(p.poll(), "fixture exited instead of running")
        return p

    def test_dead_host_lease_is_kept_while_an_emulator_runs(self):
        lock = self._dead_hostx_lease()
        qemu = f"nq{os.getpid() % 1000000}-ppc"   # <= 15 chars: Linux comm keeps it whole
        sentinel = self._named_process(qemu)
        try:
            self.env["NS_HOST_EXCLUSIVE_PGREP_NAME"] = "ns-no-such-emulator-2307"
            self.env["NS_HOST_EXCLUSIVE_PGREP_QEMU"] = f"{qemu}.*"
            sh = self.start("shared", f"touch {self.t}/ran")
            self.wait_announced(sh)
            self.assertFalse((self.t / "ran").exists())
            self.assertTrue(lock.exists())
        finally:
            sentinel.kill()
            sentinel.wait(timeout=30)
        self.assertEqual(sh.wait(HANG_S), 0)
        self.assertTrue((self.t / "ran").exists())

    def test_dead_host_lease_is_reclaimed_past_a_process_that_only_mentions_qemu(self):
        # 2026-11-21 (#3117 app census attempt 1): `pgrep -f qemu-system-ppc` matched a
        # queued lock waiter whose bash -c script text named QEMU. The check now matches
        # the executable name, so such a process must not keep a dead lease alive.
        lock = self._dead_hostx_lease()
        qemu = f"nq{os.getpid() % 1000000}-ppc"
        self._named_process(qemu, mention=qemu)
        self.env["NS_HOST_EXCLUSIVE_PGREP_NAME"] = "ns-no-such-emulator-2307"
        self.env["NS_HOST_EXCLUSIVE_PGREP_QEMU"] = f"{qemu}.*"
        p = self.start("shared", f"touch {self.t}/ran")
        self.assertEqual(p.wait(HANG_S), 0, p.stderr.read())
        self.assertTrue((self.t / "ran").exists())
        self.assertFalse(lock.exists())

    def test_default_qemu_pattern_matches_the_executable_not_argument_text(self):
        """Run the shared helper and slot drain name pattern against owned fixtures.

        Shared-host safe: it asserts only about its own two fixture PIDs, never that the
        host has no QEMU. The named fixture lives about a second; its name is unique."""
        pattern = re.compile(r'pgrep -x "\$\{NS_HOST_EXCLUSIVE_PGREP_QEMU:-([^}]*)\}"')
        slot = (TOOL.parent / "ss-slot-boot.sh").read_text()
        helper = (TOOL.parent / "ns_lease_reclaim.py").read_text()
        self.assertEqual(pattern.findall(slot), [QEMU_NAME])
        self.assertIn('["pgrep", "-x", name]', helper)
        default = QEMU_NAME
        tag = f"{os.getpid() % 10000:04d}"
        mentions = self._named_process("ns-mention", mention=f"qemu-system-ppc-{tag}")
        named = self._named_process(f"qemu-system-ppc{tag}")
        try:
            hits = subprocess.run(["pgrep", "-x", default], capture_output=True,
                                  text=True, timeout=60).stdout.split()
            self.assertIn(str(named.pid), hits, "a real-named QEMU must still block")
            self.assertNotIn(str(mentions.pid), hits, "argument text alone must not block")
        finally:
            os.killpg(named.pid, signal.SIGKILL)
            named.wait(timeout=30)

    def test_live_host_lease_is_never_reclaimed(self):
        # The owner must be a live process that is NOT our ancestor (an ancestor owner is
        # "already admitted" and passes through by design, #3679).
        other = subprocess.Popen(["sleep", "300"])
        self.procs.append(other)
        lock = self.t / "hostx" / "lock"
        lock.mkdir(parents=True)
        (lock / "owner_pid").write_text(f"{other.pid}\n")
        self.env["NS_HOST_EXCLUSIVE_PGREP_NAME"] = "ns-no-such-emulator-2307"
        self.env["NS_HOST_EXCLUSIVE_PGREP_QEMU"] = "ns-no-such-qemu-2307"
        sh = self.start("shared", f"touch {self.t}/ran")
        self.wait_announced(sh)
        self.assertFalse((self.t / "ran").exists())
        self.assertTrue(lock.exists())
        (lock / "owner_pid").unlink()
        lock.rmdir()
        self.assertEqual(sh.wait(HANG_S), 0)

    def _stat_with_failed_bsd_stdout(self, mtime):
        # GNU stat -f prints filesystem status before failing on "%m". Model that
        # command contract without requiring coreutils on the macOS test host.
        bindir = self.t / "bin"
        bindir.mkdir()
        stat = bindir / "stat"
        stat.write_text("#!/bin/sh\n"
                        "case \"$1\" in\n"
                        "  -f) printf 'File: fixture\\nType: filesystem\\n'; exit 1 ;;\n"
                        f"  -c) printf '%s\\n' '{mtime}'; exit 0 ;;\n"
                        "  *) exit 2 ;;\n"
                        "esac\n")
        stat.chmod(0o755)
        self.env["PATH"] = str(bindir) + os.pathsep + self.env["PATH"]

    def test_old_unattributed_shared_tokens_discard_failed_stat_stdout(self):
        self._stat_with_failed_bsd_stdout(int(time.time()) - 2000)
        for k in range(3):
            token = self.t / "shared" / f"token{k}"
            token.mkdir(parents=True)
            # The locked decision now revalidates the actual descriptor timestamp.
            old = time.time() - 2000
            os.utime(token, (old, old))
        sh = self.start("shared", f"touch {self.t}/ran", "--wait", "1")
        self.assertEqual(sh.wait(HANG_S), 0, sh.stderr.read())
        self.assertTrue((self.t / "ran").exists())
        self.assertIn("state=UNATTRIBUTED-OLD", (self.t / "reclaims").read_text())

    def test_fresh_unattributed_shared_tokens_survive_stat_fallback(self):
        self._stat_with_failed_bsd_stdout(int(time.time()))
        for k in range(3):
            (self.t / "shared" / f"token{k}").mkdir(parents=True)
        sh = self.start("shared", f"touch {self.t}/ran", "--wait", "1")
        self.assertEqual(sh.wait(HANG_S), 3)
        err = sh.stderr.read()
        self.assertIn("shared token0: UNATTRIBUTED-FRESH", err)
        self.assertFalse((self.t / "ran").exists())
        self.assertFalse((self.t / "reclaims").exists())

    def test_old_ownerless_host_lease_checks_the_directory_mtime(self):
        self._stat_with_failed_bsd_stdout(int(time.time()) - 10)
        lock = self.t / "hostx" / "lock"
        lock.mkdir(parents=True)
        old = time.time() - 10
        os.utime(lock, (old, old))
        self.env["NS_HOST_EXCLUSIVE_PGREP_NAME"] = "ns-no-such-emulator-stat"
        self.env["NS_HOST_EXCLUSIVE_PGREP_QEMU"] = "ns-no-such-qemu-stat"
        sh = self.start("shared", f"touch {self.t}/ran")
        self.assertEqual(sh.wait(HANG_S), 0, sh.stderr.read())
        self.assertTrue((self.t / "ran").exists())
        self.assertFalse(lock.exists())
        self.assertIn("state=HOSTX-DEAD-OWNER", (self.t / "reclaims").read_text())

    def test_dead_token_is_reclaimed_and_logged(self):
        for k in range(3):
            d = self.t / "shared" / f"token{k}"
            d.mkdir(parents=True)
            (d / "owner").write_text("pid=999999\nstarted=x\npurpose=crashed\n")
        sh = self.start("shared", f"touch {self.t}/ran")
        self.assertEqual(sh.wait(HANG_S), 0)
        self.assertTrue((self.t / "ran").exists())
        self.assertIn("state=DEAD", (self.t / "reclaims").read_text())

    def test_live_exclusive_is_never_reclaimed(self):
        # The owner must be a live process that is NOT our ancestor (an ancestor owner is
        # "already admitted" and passes through by design).
        other = subprocess.Popen(["sleep", "300"])
        self.procs.append(other)
        lock = self.t / "lock"
        lock.mkdir()
        (lock / "owner").write_text(f"pid={other.pid}\nstarted=x\npurpose=live\n")
        sh = self.start("shared", f"touch {self.t}/ran", "--wait", "1")
        self.assertEqual(sh.wait(HANG_S), 3)
        self.assertFalse((self.t / "ran").exists())
        self.assertTrue(lock.exists())

    def test_exit_code_propagates_and_everything_is_released(self):
        p = self.start("shared", "exit 7")
        self.assertEqual(p.wait(HANG_S), 7)
        self.assertEqual(list((self.t / "shared").glob("token*")), [])
        p = self.start("exclusive", "exit 5")
        self.assertEqual(p.wait(HANG_S), 5)
        self.assertFalse((self.t / "lock").exists())

    def test_admitted_child_passes_straight_through(self):
        # A shared holder's child runs another shared command: no second token, no wait.
        p = self.start("shared", f"test \"$NS_BOOT_ADMITTED\" = shared && {shlex.quote(str(TOOL))} shared -- touch {self.t}/inner")
        self.assertEqual(p.wait(HANG_S), 0, p.stderr.read())
        self.assertTrue((self.t / "inner").exists())

    def test_exclusive_child_of_a_shared_holder_is_refused(self):
        # A shared admission must not pass an exclusive (timing) request straight through:
        # the child would run beside other shared boots while labelled exclusive.
        p = self.start("shared", f"{shlex.quote(str(TOOL))} exclusive --measurement -- touch {self.t}/inner")
        self.assertEqual(p.wait(HANG_S), 2, p.stderr.read())
        self.assertFalse((self.t / "inner").exists())

    def test_legacy_admitted_1_is_read_as_shared(self):
        env = {**self.env, "NS_BOOT_ADMITTED": "1"}
        p = subprocess.Popen([str(TOOL), "exclusive", "--", "touch", str(self.t / "inner")],
                             env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.procs.append(p)
        self.assertEqual(p.wait(HANG_S), 2)
        self.assertFalse((self.t / "inner").exists())

    def test_exclusive_child_of_an_exclusive_holder_passes_through(self):
        p = self.start("exclusive", f"test \"$NS_BOOT_ADMITTED\" = exclusive && "
                       f"{shlex.quote(str(TOOL))} exclusive -- touch {self.t}/inner")
        self.assertEqual(p.wait(HANG_S), 0, p.stderr.read())
        self.assertTrue((self.t / "inner").exists())

    def test_exclusive_requeues_when_the_host_lease_appears_during_the_drain(self):
        # A slot-wrapper --exclusive boot takes only the machine-wide lease. If it lands
        # while we drain shared boots, we must not start alongside it once they exit.
        holder = self.start("shared", f"touch {self.t}/s; read -r _", stdin=subprocess.PIPE)
        self.assertTrue(self.wait_for(self.t / "s"))
        ex = self.start("exclusive", f"touch {self.t}/x")
        self.assertTrue(self.wait_for(self.t / "lock" / "owner"), "exclusive never took its lock")
        # Atomically publish hostx with a live owner_pid so dead lease reclaim cannot reclaim
        # it as ownerless while we wait (#3436).
        stage = self.t / "hostx" / "staging-lock"
        stage.mkdir(parents=True)
        (stage / "owner_pid").write_text(f"{os.getpid()}\n")
        hostx = self.t / "hostx" / "lock"
        stage.rename(hostx)
        holder.stdin.write("\n")
        holder.stdin.close()
        self.assertEqual(holder.wait(HANG_S), 0)
        # Bounded wait for exclusive to notice the host lease, step aside, and release its
        # lock (logging re-queueing) before we release the host lease (#3436). An arbitrary
        # 1.5s sleep could rmdir hostx before a loaded runner finished draining the shared boot.
        deadline = time.monotonic() + HANG_S
        while (self.t / "lock" / "owner").exists() and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertFalse((self.t / "lock" / "owner").exists(), "exclusive never released its lock to re-queue")
        self.assertFalse((self.t / "x").exists(), "exclusive ran while the host lease was held")
        (hostx / "owner_pid").unlink()
        hostx.rmdir()
        rc = ex.wait(HANG_S)
        err = ex.stderr.read()
        self.assertEqual(rc, 0, err)
        self.assertTrue((self.t / "x").exists())
        self.assertIn("re-queueing", err)

    def test_exclusive_owner_ancestor_is_not_deadlocked(self):
        # An agent holds the exclusive lock by hand and runs `make e2e` (shared) beneath it.
        lock = self.t / "lock"
        lock.mkdir()
        (lock / "owner").write_text(f"pid={os.getpid()}\nstarted=x\npurpose=agent\n")
        p = self.start("shared", f"touch {self.t}/ran", "--wait", "3")
        self.assertEqual(p.wait(HANG_S), 0, p.stderr.read())
        self.assertTrue((self.t / "ran").exists())

    def test_linux_status_parser_refuses_incomplete_or_ambiguous_parent(self):
        # Execute the production function, not a second parser. The existing prefix
        # fixture ends before dispatch/bootstrap, so input cannot authorize a lease.
        prefix = TOOL.read_text().split("# Internal: one locked reclaim step", 1)[0]
        program = prefix + '''
result=unset
linux_parent_from_status 42 result || exit 17
printf '%s\n' "$result"
'''
        script = self.t / "status-parser.sh"
        script.write_text(program)
        valid = "Name:\todd ) name (\\n\nPid:\t42\nPPid:\t7\nState:\tS (sleeping)\n"
        for label, data, expected in (
            ("valid", valid, "7\n"),
            ("root-parent", "Pid: 42\nPPid: 0\n", "0\n"),
            ("missing-pid", "PPid: 7\n", None),
            ("wrong-pid", "Pid: 43\nPPid: 7\n", None),
            ("missing-parent", "Pid: 42\n", None),
            ("duplicate-pid", valid + "Pid: 42\n", None),
            ("duplicate-parent", valid + "PPid: 8\n", None),
            ("bad-parent", "Pid: 42\nPPid: unknown\n", None),
            ("extra-parent", "Pid: 42\nPPid: 7 8\n", None),
            ("self-parent", "Pid: 42\nPPid: 42\n", None),
            ("negative-parent", "Pid: 42\nPPid: -1\n", None),
        ):
            with self.subTest(label=label):
                result = subprocess.run(["bash", str(script)], input=data, env=self.env,
                                        text=True, capture_output=True, timeout=30)
                self.assertEqual(result.returncode, 0 if expected is not None else 17, result.stderr)
                self.assertEqual(result.stdout, expected or "")

    @unittest.skipUnless(sys.platform.startswith("linux"), "real Linux /proc required")
    def test_linux_status_reads_real_odd_name_and_refuses_gone_process(self):
        child = subprocess.Popen([sys.executable, "-c", """
import ctypes, sys
ctypes.CDLL(None).prctl(15, b'odd ) name (', 0, 0, 0)
print('READY', flush=True)
sys.stdin.read()
"""], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.procs.append(child)
        ready, _, _ = select.select([child.stdout], [], [], 30)
        self.assertTrue(ready)
        self.assertEqual(child.stdout.readline(), "READY\n")
        prefix = TOOL.read_text().split("# Internal: one locked reclaim step", 1)[0]
        program = prefix + f'''
result=unset
linux_parent_from_status {child.pid} result 2>/dev/null </proc/{child.pid}/status || exit 17
printf '%s\n' "$result"
'''
        script = self.t / "real-status-parser.sh"
        script.write_text(program)
        self.assertIn("odd ) name (", Path(f"/proc/{child.pid}/status").read_text())
        alive = subprocess.run(["bash", str(script)], env=self.env, text=True,
                               capture_output=True, timeout=30)
        self.assertEqual(alive.returncode, 0, alive.stderr)
        self.assertEqual(alive.stdout.strip(), str(os.getpid()))
        child.stdin.close()
        child.wait(timeout=30)
        gone = subprocess.run(["bash", str(script)], env=self.env, text=True,
                              capture_output=True, timeout=30)
        self.assertEqual(gone.returncode, 17)
        self.assertEqual(gone.stdout, "")

    @unittest.skipUnless(sys.platform.startswith("linux"), "real Linux ancestry required")
    def test_linux_ancestry_preserves_admission_without_delayed_ps_queries(self):
        real_ps = shutil.which("ps")
        shim_dir = self.t / "ps-shim"
        shim_dir.mkdir()
        shim = shim_dir / "ps"
        shim.write_text(f'''#!{sys.executable}
import json, os, sys, time
args = sys.argv[1:]
if len(args) == 4 and args[:3] == ['-o', 'ppid=', '-p']:
    with open(os.environ['NS_TEST_ANCESTRY_PS_LOG'], 'a') as log:
        log.write(json.dumps(args) + '\\n')
    time.sleep(0.15)
    # Stub only the external census dependency, using independently parsed kernel
    # stat data. The real fallback still makes every PATH query and ancestry hop.
    try:
        with open("/proc/" + args[3] + "/stat") as status:
            parent = status.read().rsplit(")", 1)[1].split()[1]
        assert parent.isdecimal()
    except (OSError, IndexError, AssertionError):
        sys.exit(1)
    print(parent)
    sys.exit(0)
os.execv({real_ps!r}, [{real_ps!r}, *args])
''')
        shim.chmod(0o755)
        # Force the preserved ps fallback as a dependency-stubbed mutation control.
        # This checks query work and admission parity, not real ps runtime latency.
        # All other code is identical, and both arms enter through ns-host-lease.
        legacy = self.t / "fallback-control"
        legacy.mkdir()
        source = TOOL.read_text()
        branch = 'if [[ "$OSTYPE" == linux* ]]; then'
        self.assertEqual(source.count(branch), 1)
        (legacy / TOOL.name).write_text(source.replace(branch, "if false; then"))
        (legacy / TOOL.name).chmod(0o755)
        for name in ("ns-host-lease", "ns_lease_reclaim.py"):
            shutil.copy2(TOOL.parent / name, legacy / name)
        foreign = subprocess.Popen(["sleep", "300"])
        self.procs.append(foreign)
        for label, boot_owner, host_owner, expected in (
            ("boot-ancestor", os.getpid(), None, 0),
            ("host-ancestor", None, os.getpid(), 0),
            ("both-ancestor", os.getpid(), os.getpid(), 0),
            ("sibling", None, foreign.pid, 76),
            ("foreign-boot", foreign.pid, os.getpid(), 76),
            ("foreign-host", os.getpid(), foreign.pid, 76),
        ):
            results = {}
            for arm, front in (("fallback", legacy / "ns-host-lease"),
                               ("candidate", TOOL.parent / "ns-host-lease")):
                with self.subTest(case=label, arm=arm):
                    root = self.t / f"{label}-{arm}"
                    root.mkdir()
                    lock, host = root / "lock", root / "hostx" / "lock"
                    owners = {}
                    if boot_owner is not None:
                        lock.mkdir()
                        owners[lock / "owner"] = f"pid={boot_owner}\nmode=exclusive\n".encode()
                    if host_owner is not None:
                        host.mkdir(parents=True)
                        owners[host / "owner_pid"] = f"{host_owner}\n".encode()
                        owners[host / "token"] = b"controlled-live-holder\n"
                    for path, data in owners.items():
                        path.write_bytes(data)
                    marker, queries = root / "ran", root / "queries"
                    env = {**self.env, "NS_BOOT_ADMITTED": "",
                           # A container's BASH_ENV can reset PATH before the shim
                           # runs. Both arms need the same controlled executable lookup.
                           "BASH_ENV": "",
                           "NS_BOOT_LOCK_ROOT": str(lock), "NS_HOST_EXCLUSIVE_ROOT": str(root / "hostx"),
                           "NS_BOOT_SHARED_ROOT": str(root / "shared"),
                           "NS_BOOT_LOCK_RECLAIMS": str(root / "reclaims"),
                           "NS_TEST_ANCESTRY_PS_LOG": str(queries),
                           "PATH": str(shim_dir) + os.pathsep + os.environ["PATH"]}
                    started = time.monotonic()
                    result = subprocess.run([str(front), "shared", "--wait", "0", "--refuse-rc", "76",
                                             "--status-lines", "--", "touch", str(marker)],
                                            env=env, text=True, capture_output=True, timeout=30)
                    elapsed = time.monotonic() - started
                    self.assertEqual(result.returncode, expected, result.stderr)
                    self.assertEqual(marker.exists(), expected == 0)
                    self.assertEqual("via=parent" in result.stderr, expected == 0)
                    self.assertEqual({p: p.read_bytes() for p in owners}, owners)
                    calls = queries.read_text().splitlines() if queries.exists() else []
                    self.assertEqual(bool(calls), arm == "fallback")
                    receipts = [re.sub(r"waited_s=\d+", "waited_s=<elapsed>", line)
                                for line in result.stderr.splitlines() if line.startswith("[BOOT-ADMISSION]")]
                    results[arm] = (result.returncode, marker.exists(), receipts)
                    print(json.dumps({"ancestry_case": label, "arm": arm,
                                      "ancestry_ps_calls": len(calls), "elapsed_s": round(elapsed, 3)}), flush=True)
            # A failed subtest retains its original exception; do not obscure a
            # timeout or assertion with an unrelated missing-result IndexError.
            if len(results) == 2:
                self.assertEqual(results["fallback"], results["candidate"],
                                 "optimization changed admission outcome or receipts")

    def test_hostx_owner_ancestor_is_not_deadlocked(self):
        # #3679: HostExclusiveLease / `ss-slot-boot.sh --exclusive` holds $HOSTX_ROOT/lock
        # without exporting NS_BOOT_ADMITTED; a descendant packaged boot (shared --status-lines)
        # or nested exclusive call must pass through instead of waiting on its own ancestor.
        hostx = self.t / "hostx" / "lock"
        hostx.mkdir(parents=True)
        (hostx / "owner_pid").write_text(f"{os.getpid()}\n")
        (hostx / "token").write_text(f"{os.getpid()}-fixture\n")
        env = {**self.env, "NS_BOOT_ADMITTED": "", "NS_BOOT_SHARED_MAX": "1"}
        # Even a filled shared cap must not stall a descendant of the exclusive host lease.
        token0 = self.t / "shared" / "token0"
        token0.mkdir(parents=True)
        (token0 / "owner").write_text(f"pid={os.getpid()}\npurpose=held\nmode=shared\n")
        grand_inner = (
            f"{shlex.quote(str(TOOL))} shared --wait 0 --refuse-rc 76 "
            f"--status-lines -- touch {shlex.quote(str(self.t / 'ran-grand'))}"
        )
        for label, cmd in (
            ("direct-shared", [str(TOOL), "shared", "--wait", "0", "--refuse-rc", "76",
                               "--status-lines", "--", "touch", str(self.t / "ran-direct")]),
            ("grandchild-shared", ["bash", "-c", f"bash -c {shlex.quote(grand_inner)}"]),
            ("direct-exclusive", [str(TOOL), "exclusive", "--wait", "0", "--refuse-rc", "76",
                                  "--", "touch", str(self.t / "ran-excl")]),
        ):
            with self.subTest(label=label):
                r = subprocess.run(cmd, env=env, text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(r.returncode, 0, r.stderr)
                if label != "direct-exclusive":
                    self.assertIn("[BOOT-ADMISSION] state=admitted waited_s=0 via=parent", r.stderr)
        self.assertTrue((self.t / "ran-direct").exists())
        self.assertTrue((self.t / "ran-grand").exists())
        self.assertTrue((self.t / "ran-excl").exists())
        self.assertTrue(hostx.exists())

    def test_foreign_host_lease_still_blocks_shared_when_live_owner_pid_is_set(self):
        foreign = subprocess.Popen(["sleep", "300"])
        self.procs.append(foreign)
        hostx = self.t / "hostx" / "lock"
        hostx.mkdir(parents=True)
        (hostx / "owner_pid").write_text(f"{foreign.pid}\n")
        (hostx / "token").write_text(f"{foreign.pid}-foreign\n")
        env = {**self.env, "NS_BOOT_ADMITTED": ""}
        r = subprocess.run([str(TOOL), "shared", "--wait", "1", "--refuse-rc", "76",
                            "--status-lines", "--", "touch", str(self.t / "ran")],
                           env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertFalse((self.t / "ran").exists())
        self.assertIn("state=timeout reason=exclusive", r.stderr)
        self.assertTrue(hostx.exists())

    def test_dead_or_invalid_hostx_owner_is_not_ancestor_and_dead_reclaims(self):
        dead = subprocess.Popen(["true"])
        dead.wait(timeout=30)
        hostx = self.t / "hostx" / "lock"
        hostx.mkdir(parents=True)
        (hostx / "owner_pid").write_text(f"{dead.pid}\n")
        (hostx / "token").write_text(f"slot-boot-{dead.pid}-dead\n")
        env = {**self.env, "NS_BOOT_ADMITTED": "",
               "NS_HOST_EXCLUSIVE_PGREP_NAME": "ns-no-such-emulator-3679",
               "NS_HOST_EXCLUSIVE_PGREP_QEMU": "ns-no-such-qemu-3679"}
        r = subprocess.run([str(TOOL), "shared", "--wait", str(ADMIT_S), "--refuse-rc", "76",
                            "--status-lines", "--", "touch", str(self.t / "ran-dead")],
                           env=env, text=True, capture_output=True, timeout=ADMIT_S + HANG_S)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((self.t / "ran-dead").exists())
        self.assertFalse(hostx.exists())
        self.assertNotIn("via=parent", r.stderr)
        self.assertIn("state=HOSTX-DEAD-OWNER", (self.t / "reclaims").read_text())

        # Invalid/malformed owner_pid (including pid=1 or multi-line) and symlinks (#3021)
        # must fail closed and never satisfy ancestor exemption.
        real_pid = self.t / "real-owner-pid"
        real_pid.write_text(f"{os.getpid()}\n")
        for label, setup in (
            ("pid-1", lambda d: (d / "owner_pid").write_text("1\n")),
            ("pid-0", lambda d: (d / "owner_pid").write_text("0\n")),
            ("multiline", lambda d: (d / "owner_pid").write_text(f"{os.getpid()}\n{os.getpid()}\n")),
            ("garbage", lambda d: (d / "owner_pid").write_text("not-a-pid\n")),
            ("symlink-owner", lambda d: (d / "owner_pid").symlink_to(real_pid)),
        ):
            with self.subTest(label=label):
                shutil.rmtree(hostx, ignore_errors=True)
                hostx.mkdir(parents=True)
                setup(hostx)
                refused = subprocess.run([str(TOOL), "shared", "--wait", "0", "--refuse-rc", "76",
                                          "--status-lines", "--", "touch", str(self.t / f"ran-{label}")],
                                         env=env, text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(refused.returncode, 76, refused.stderr)
                self.assertFalse((self.t / f"ran-{label}").exists())
                self.assertIn("state=timeout reason=exclusive", refused.stderr)

        shutil.rmtree(hostx, ignore_errors=True)
        real_dir = self.t / "hostx" / "real-lock-dir"
        real_dir.mkdir(parents=True)
        (real_dir / "owner_pid").write_text(f"{os.getpid()}\n")
        hostx.symlink_to(real_dir)
        refused_dir_link = subprocess.run([str(TOOL), "shared", "--wait", "0", "--refuse-rc", "76",
                                           "--status-lines", "--", "touch", str(self.t / "ran-dir-link")],
                                          env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(refused_dir_link.returncode, 76, refused_dir_link.stderr)
        self.assertFalse((self.t / "ran-dir-link").exists())

    def test_foreign_boot_lock_blocks_even_when_hostx_owner_is_ancestor(self):
        hostx = self.t / "hostx" / "lock"
        hostx.mkdir(parents=True)
        (hostx / "owner_pid").write_text(f"{os.getpid()}\n")
        (hostx / "token").write_text(f"{os.getpid()}-ancestor\n")
        foreign = subprocess.Popen(["sleep", "300"])
        self.procs.append(foreign)
        lock = self.t / "lock"
        lock.mkdir()
        (lock / "owner").write_text(f"pid={foreign.pid}\npurpose=foreign\nmode=exclusive\n")
        env = {**self.env, "NS_BOOT_ADMITTED": ""}

        refused = subprocess.run([str(TOOL), "shared", "--wait", "0", "--refuse-rc", "76",
                                  "--status-lines", "--", "touch", str(self.t / "ran-blocked")],
                                 env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(refused.returncode, 76, refused.stderr)
        self.assertFalse((self.t / "ran-blocked").exists())
        self.assertIn("state=timeout reason=exclusive", refused.stderr)

        # Unattributed $LOCK_ROOT also blocks (never assume an ownerless lock is ours).
        (lock / "owner").unlink()
        refused_unattr = subprocess.run([str(TOOL), "shared", "--wait", "0", "--refuse-rc", "76",
                                         "--status-lines", "--", "touch", str(self.t / "ran-unattr")],
                                        env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(refused_unattr.returncode, 76, refused_unattr.stderr)
        self.assertFalse((self.t / "ran-unattr").exists())

        # Once the foreign $LOCK_ROOT clears while our ancestor still holds $HOSTX_ROOT/lock,
        # the waiting descendant proceeds via parent rather than self-deadlocking on $HOSTX_ROOT/lock.
        (lock / "owner").write_text(f"pid={foreign.pid}\npurpose=foreign\nmode=exclusive\n")
        waiter = subprocess.Popen([str(TOOL), "shared", "--wait", str(ADMIT_S), "--status-lines",
                                   "--", "touch", str(self.t / "ran-after-release")],
                                  env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.procs.append(waiter)
        ready, _, _ = select.select([waiter.stderr], [], [], HANG_S)
        self.assertTrue(ready, "waiter never reported queueing")
        self.assertEqual(waiter.stderr.readline().strip(),
                         f"[BOOT-ADMISSION] state=waiting reason=exclusive bound_s={ADMIT_S} max=3")
        self.assertFalse((self.t / "ran-after-release").exists())
        (lock / "owner").unlink()
        lock.rmdir()
        rc = waiter.wait(ADMIT_S + HANG_S)
        err = waiter.stderr.read()
        self.assertEqual(rc, 0, err)
        self.assertTrue((self.t / "ran-after-release").exists())
        self.assertIn("via=parent", err)

        # Symmetric: ancestor $LOCK_ROOT + foreign $HOSTX_ROOT/lock must still block.
        lock.mkdir()
        (lock / "owner").write_text(f"pid={os.getpid()}\npurpose=agent\nmode=exclusive\n")
        (hostx / "owner_pid").write_text(f"{foreign.pid}\n")
        refused_sym = subprocess.run([str(TOOL), "shared", "--wait", "0", "--refuse-rc", "76",
                                      "--status-lines", "--", "touch", str(self.t / "ran-sym")],
                                     env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(refused_sym.returncode, 76, refused_sym.stderr)
        self.assertFalse((self.t / "ran-sym").exists())

    def test_foreign_shared_steps_aside_if_hostx_appears_after_claim(self):
        # Post-claim re-check in claim_token(): if a foreign $HOSTX_ROOT/lock appears
        # immediately after a shared boot wins token0, it releases token0 and waits.
        foreign = subprocess.Popen(["sleep", "300"])
        self.procs.append(foreign)
        bindir = self.t / "hostx-race-proxy"
        bindir.mkdir()
        real_python = shutil.which("python3")
        hostx = self.t / "hostx" / "lock"
        proxy = bindir / "python3"
        proxy.write_text("#!/bin/bash\n"
                         f"{shlex.quote(real_python)} \"$@\"; rc=$?\n"
                         'if [ "$rc" = 0 ] && [ "${5:-}" = claim ]; then\n'
                         f'  mkdir -p {shlex.quote(str(hostx))}\n'
                         f'  printf "{foreign.pid}\\n" > {shlex.quote(str(hostx / "owner_pid"))}\n'
                         'fi\n'
                         'exit "$rc"\n')
        proxy.chmod(0o755)
        env = {**self.env, "NS_BOOT_ADMITTED": "",
               "PATH": str(bindir) + os.pathsep + self.env["PATH"]}
        r = subprocess.run([str(TOOL), "shared", "--wait", "1", "--refuse-rc", "76",
                            "--status-lines", "--", "touch", str(self.t / "ran")],
                           env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertFalse((self.t / "ran").exists())
        self.assertFalse((self.t / "shared" / "token0").exists(), "stepped-aside token was left behind")
        self.assertIn("state=timeout reason=exclusive", r.stderr)

    def test_measurement_requires_exclusive(self):
        p = self.start("shared", "true", "--measurement")
        self.assertEqual(p.wait(HANG_S), 2)
        p = self.start("exclusive", f"grep -q measurement=1 {self.t}/lock/owner", "--measurement")
        self.assertEqual(p.wait(HANG_S), 0)


    # ---- 2026-11-08: signal forwarding, refusal status, drain bound ------------------
    def test_term_is_forwarded_and_the_token_held_until_the_child_exits(self):
        # sheep boot runs ss-slot-boot.sh under a token; its TERM teardown must run.
        p = self.start("shared", f"trap 'sleep 1; touch {self.t}/tore-down; exit 0' TERM; "
                                 f"touch {self.t}/up; while :; do sleep 0.1; done")
        self.assertTrue(self.wait_for(self.t / "up"))
        p.terminate()
        p.wait(HANG_S)
        self.assertTrue((self.t / "tore-down").exists(), "the child never saw TERM")
        self.assertFalse(any((self.t / "shared").glob("token*")), "token not released")

    def test_admission_timeout_uses_refuse_rc_and_command_status_is_kept(self):
        held = self.start("exclusive", f"touch {self.t}/x; read -r _", stdin=subprocess.PIPE)
        self.assertTrue(self.wait_for(self.t / "x"))
        refused = subprocess.run([str(TOOL), "exclusive", "--wait", "0", "--refuse-rc", "75",
                                  "--", "true"], env=self.env, text=True, capture_output=True,
                                 timeout=HANG_S)
        self.assertEqual(refused.returncode, 75, refused.stderr)
        held.stdin.write("\n"); held.stdin.close(); held.wait(HANG_S)
        ran = subprocess.run([str(TOOL), "exclusive", "--refuse-rc", "75", "--", "bash", "-c", "exit 3"],
                             env=self.env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(ran.returncode, 3, ran.stderr)

    def test_drain_wait_is_separate_from_the_queue_wait(self):
        # --wait 0 refuses a held exclusive lock at once but still drains shared boots.
        shared = self.start("shared", f"touch {self.t}/s; sleep 1.5")
        self.assertTrue(self.wait_for(self.t / "s"))
        ran = subprocess.run([str(TOOL), "exclusive", "--wait", "0", "--drain-wait", "30",
                              "--", "true"], env=self.env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertIsNotNone(shared.poll(), "exclusive ran beside a live shared boot")

    def test_wait_default_follows_ns_host_wait(self):
        held = self.start("exclusive", f"touch {self.t}/x; read -r _", stdin=subprocess.PIPE)
        self.assertTrue(self.wait_for(self.t / "x"))
        start = time.monotonic()
        refused = subprocess.run([str(TOOL), "exclusive", "--", "true"],
                                 env={**self.env, "NS_HOST_WAIT": "1"}, text=True,
                                 capture_output=True, timeout=HANG_S)
        self.assertEqual(refused.returncode, 3, refused.stderr)
        self.assertLess(time.monotonic() - start, HANG_S)  # vs the 7200 s default
        held.stdin.write("\n"); held.stdin.close(); held.wait(HANG_S)


class AdmissionStatusLines(unittest.TestCase):
    """--status-lines: the packaged app's bounded, visible admission wait (#2979).

    Private roots only (the #2953/#2968 rule): setUp below fails if any root escapes the temp dir,
    so these tests never wait on, or block, the host's real boot tokens."""

    ROOTS = ("NS_BOOT_LOCK_ROOT", "NS_BOOT_SHARED_ROOT", "NS_HOST_EXCLUSIVE_ROOT",
             "NS_BOOT_LOCK_RECLAIMS", "NS_GATES_LOCK_ROOT")

    # BootLock's fixtures, without re-running BootLock's own tests in this class.
    tearDown = BootLock.tearDown
    start = BootLock.start
    wait_for = BootLock.wait_for

    def setUp(self):
        BootLock.setUp(self)
        self.env["NS_BOOT_ADMITTED"] = ""
        base = os.path.realpath(self.t)
        for name in self.ROOTS:
            self.assertTrue(os.path.realpath(self.env[name]).startswith(base + os.sep),
                            f"{name} is not private: {self.env[name]}")

    def hold_token(self, k=0, pid=None):
        token = self.t / "shared" / f"token{k}"
        token.mkdir(parents=True)
        (token / "owner").write_text(f"pid={pid or os.getpid()}\npurpose=held\nmode=shared\n")
        return token

    def foreign_exclusive(self):
        # Live but not our ancestor, so it is a real exclusive holder, not a parent admission.
        holder = subprocess.Popen(["sleep", "60"])
        self.procs.append(holder)
        (self.t / "lock").mkdir()
        (self.t / "lock" / "owner").write_text(f"pid={holder.pid}\npurpose=gate\nmode=exclusive\n")
        return holder

    def run_shared(self, *extra, env=None, timeout=HANG_S):
        try:
            return subprocess.run([str(TOOL), "shared", *extra, "--", "bash", "-c", f"touch {self.t}/ran"],
                                  env=env or self.env, text=True, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            self.fail(f"admission outlived its --wait bound by more than {timeout} s")

    @staticmethod
    def admission(stderr):
        return [line for line in stderr.splitlines() if line.startswith("[BOOT-ADMISSION] ")]

    def test_cap_wait_is_bounded_reported_and_refused_with_the_callers_status(self):
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.hold_token()
        # An ignored bound means the default 7200 s: run_shared's HANG_S timeout fails it.
        r = self.run_shared("--wait", "1", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertFalse((self.t / "ran").exists())
        lines = self.admission(r.stderr)
        self.assertEqual(lines[0], "[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=1 max=1")
        self.assertRegex(lines[-1], r"^\[BOOT-ADMISSION\] state=timeout reason=shared-cap waited_s=\d+ bound_s=1$")
        self.assertEqual(len(lines), 2, lines)
        # The CLI's human lines are still printed beside the machine ones. The human "waiting"
        # line is not asserted: unchanged CLI behaviour skips it when the first pass already
        # outlives a 1 s bound (seen 1/20 under load); the machine waiting line is guaranteed.
        self.assertIn("ns-boot-lock: timed out waiting for a shared boot token", r.stderr)

    def test_exclusive_holder_is_reported_as_its_own_reason(self):
        self.foreign_exclusive()
        r = self.run_shared("--wait", "1", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        lines = self.admission(r.stderr)
        self.assertEqual(lines[0], "[BOOT-ADMISSION] state=waiting reason=exclusive bound_s=1 max=3")
        self.assertRegex(lines[-1], r"state=timeout reason=exclusive ")

    def test_free_token_is_admitted_at_once_and_says_so(self):
        r = self.run_shared("--wait", "1", "--status-lines")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((self.t / "ran").exists())
        # waited_s is wall time: a loaded host can spend a second spawning the claim helpers.
        lines = self.admission(r.stderr)
        self.assertEqual(len(lines), 1, lines)
        self.assertRegex(lines[0], r"^\[BOOT-ADMISSION\] state=admitted waited_s=\d+$")
        self.assertEqual(list((self.t / "shared").glob("token*")), [])

    def test_waiter_is_admitted_when_the_holder_releases(self):
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        holder = self.start("shared", f"touch {self.t}/h; read -r _", stdin=subprocess.PIPE)
        self.assertTrue(self.wait_for(self.t / "h"))
        waiter = self.start("shared", f"touch {self.t}/ran", "--wait", "30", "--status-lines")
        ready, _, _ = select.select([waiter.stderr], [], [], HANG_S)
        self.assertTrue(ready)
        self.assertEqual(waiter.stderr.readline().strip(),
                         "[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=30 max=1")
        holder.stdin.write("\n"); holder.stdin.close()
        self.assertEqual(holder.wait(HANG_S), 0)
        self.assertEqual(waiter.wait(HANG_S), 0)
        rest = waiter.stderr.read()
        self.assertRegex(rest, r"\[BOOT-ADMISSION\] state=admitted waited_s=\d+")
        self.assertTrue((self.t / "ran").exists())

    def test_dead_holder_reclaim_is_announced_before_its_grace_wait(self):
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        dead = subprocess.Popen(["true"]); dead.wait(timeout=30)
        self.hold_token(pid=dead.pid)
        r = self.run_shared("--wait", "30", "--status-lines")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.admission(r.stderr)[0],
                         "[BOOT-ADMISSION] state=waiting reason=stale bound_s=30 max=1")
        self.assertRegex(self.admission(r.stderr)[-1], r"state=admitted ")

    def test_parent_admission_passes_through_and_reports_admitted(self):
        # The golden journey: boots inside the gate's exclusive hold never wait on the bound.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.hold_token()
        r = self.run_shared("--wait", "0", "--refuse-rc", "76", "--status-lines",
                            env={**self.env, "NS_BOOT_ADMITTED": "exclusive"})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((self.t / "ran").exists())
        self.assertEqual(self.admission(r.stderr), ["[BOOT-ADMISSION] state=admitted waited_s=0 via=parent"])

    def test_without_status_lines_nothing_new_is_printed_and_defaults_hold(self):
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.hold_token()
        r = self.run_shared("--wait", "1")
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertNotIn("[BOOT-ADMISSION]", r.stderr)
        free = subprocess.run([str(TOOL), "shared", "--", "true"], env={**self.env, "NS_BOOT_SHARED_MAX": "2"},
                              text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(free.returncode, 0, free.stderr)
        self.assertNotIn("[BOOT-ADMISSION]", free.stderr)

    def test_status_lines_are_refused_for_exclusive(self):
        r = subprocess.run([str(TOOL), "exclusive", "--status-lines", "--", "true"], env=self.env,
                           text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(r.returncode, 2)
        self.assertIn("--status-lines is for shared admission only", r.stderr)

    def dead_pid(self):
        dead = subprocess.Popen(["true"])
        dead.wait(timeout=30)
        return dead.pid

    def unremovable_dead_token(self, k):
        # Same-account stand-in for another login's token in the sticky root: a read-only
        # directory whose owner file cannot be unlinked, so `rm -rf` fails.
        token = self.hold_token(k, pid=self.dead_pid())
        token.chmod(0o555)  # TemporaryDirectory's cleanup restores write permission
        return token

    @staticmethod
    def field(line, key):
        return int(re.search(rf"\b{key}=(\d+)", line).group(1))

    def test_dead_unremovable_tokens_cannot_stretch_the_bound(self):
        # #2979 review: each pass used to nap the full grace on every dead token, so three
        # unremovable ones took 3 x grace before the deadline was even checked.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "4"
        tokens = [self.unremovable_dead_token(k) for k in range(3)]
        env, trace = self.controlled_admission_clock("unremovable-bound", epoch=100)
        r = self.run_shared("--wait", "5", "--refuse-rc", "76", "--status-lines", env=env)
        self.assertEqual(r.returncode, 76, r.stderr)
        lines = self.admission(r.stderr)
        self.assertEqual(lines[0], "[BOOT-ADMISSION] state=waiting reason=stale bound_s=5 max=3")
        self.assertRegex(lines[-1], r"^\[BOOT-ADMISSION\] state=timeout reason=stale ")
        # Injected clock eliminates wall-clock host load jitter on shared CI runners (#3436):
        # bound 5 plus at most one step. Token 0's full grace ends at 4 s; a grace not cut
        # at the deadline puts token 1's at 8 s (and token 2's at 12 s).
        self.assertLessEqual(self.field(lines[-1], "waited_s"), 6, lines)
        for token in tokens:
            self.assertTrue(token.is_dir())
        self.assertFalse((self.t / "ran").exists())

    def rm_shim(self):
        """Observe the real synchronous deletion seam; no replacement removal logic."""
        bindir = self.t / "removebin"
        bindir.mkdir()
        log = self.t / "remove.log"
        shim = bindir / "python3"
        anchor = "def remove_directory(d, path, stale=False):\n"
        injected = anchor + f"    with open({str(log)!r}, 'a') as stream: stream.write(path + chr(10))\n"
        shim.write_text(f"#!{sys.executable}\nimport os,sys\n"
                        f"code = sys.argv[4].replace({anchor!r}, {injected!r})\n"
                        f"os.execv({sys.executable!r}, [{sys.executable!r}, '-I', '-S', '-c', code, *sys.argv[5:]])\n")
        shim.chmod(0o755)
        self.env["PATH"] = f"{bindir}{os.pathsep}{self.env['PATH']}"
        return log

    def test_a_dead_token_ahead_of_free_ones_costs_nothing(self):
        # Review 2 regression (a): at grace == bound a dead token0 refused every start although
        # token1 and token2 were free. Free slots are tried before any dead one is touched.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "3"
        dead = self.hold_token(0, pid=self.dead_pid())
        r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 0, r.stderr)
        # No waiting line and no grace: waited_s is wall-clock seconds, so allow 1 for a loaded
        # host spawning the claim helper (seen once in test-tools-ci); a grace nap gives >= 3.
        lines = self.admission(r.stderr)
        self.assertEqual(len(lines), 1, lines)
        self.assertRegex(lines[0], r"^\[BOOT-ADMISSION\] state=admitted waited_s=[01]$")
        self.assertTrue(dead.is_dir(), "the dead token was reclaimed instead of taking a free slot")

    def test_absolute_waiter_uses_the_recorded_epoch_at_fractional_start(self):
        from unittest import mock
        code = re.search(r"ABSOLUTE_NAP_PY='(.*?)'\nnap_until\(\)",
                         TOOL.read_text(), re.S).group(1)

        class Clock:
            def __init__(self, now, early=False):
                self.now, self.early, self.sleeps = now, early, []

            def time(self):
                return self.now

            def sleep(self, duration):
                self.sleeps.append(duration)
                self.now += duration / 2 if self.early else duration

        def execute(program, clock, deadline="103"):
            with mock.patch.dict(sys.modules, {"time": clock}), mock.patch.object(
                    sys, "argv", ["absolute-waiter", deadline]):
                exec(compile(program, "actual-absolute-waiter", "exec"), {})

        # Recorded since=100, grace=3: due stays 103, not a new fractional origin.
        for start in (100.875, 102.875, 103.125):
            with self.subTest(start=start):
                clock = Clock(start)
                execute(code, clock)
                self.assertEqual(clock.now, max(start, 103))
                self.assertEqual(clock.sleeps, [103 - start] if start < 103 else [])
        old_relative = code.replace("deadline - time.time()", "deadline - int(time.time())")
        self.assertNotEqual(old_relative, code)
        clock = Clock(100.875)
        execute(old_relative, clock)
        self.assertEqual(clock.sleeps, [3])
        self.assertEqual(clock.now, 103.875, "old rounding mutant no longer exposes the oversleep")
        with self.assertRaises(SystemExit) as failed:
            execute(code, Clock(100.875, early=True))
        self.assertEqual(failed.exception.code, 1, "an early wake authorized work before due")
        with self.assertRaises(SystemExit) as invalid:
            execute(code, Clock(100.875), deadline="invalid")
        self.assertEqual(invalid.exception.code, 1)
        print("ABSOLUTE-WAIT recorded_due=103 start=100.875 actual_sleep=2.125 old_mutant_sleep=3", flush=True)

    def test_absolute_waiter_failure_cannot_authorize_bounded_reclaim(self):
        source = TOOL.read_text().split("# Internal: one locked reclaim step", 1)[0]
        guarded = 'nap_until "$due" || return 1'
        self.assertEqual(source.count(guarded), 1, "wait failure mutant seam moved")
        token = self.hold_token(0, pid=self.dead_pid())
        owner = (token / "owner").read_bytes()
        checksum = "".join(subprocess.check_output(["cksum"], input=owner, timeout=60).decode().split())
        pid = owner.decode().splitlines()[0][4:]
        snapshot = f"{pid}|0|{checksum}|100|{checksum}"
        for program, unsafe in ((source, False), (source.replace(guarded, 'nap_until "$due"'), True)):
            with self.subTest(unsafe=unsafe):
                marker = self.t / f"mutation-{unsafe}"
                tool = self.t / f"wait-failure-{unsafe}"
                tool.write_text(program + """
now() { echo 100; }
python3() { return 77; }  # failed actual waiter startup
GRACE_S=3
# A spy at the real mutation seam records whether the failed waiter reached it.
with_reclaim_lock() { : > "$TEST_MUTATION_MARKER"; return 0; }
reclaim_dead_bounded "$1" 105 "$2"
exit $?
""")
                tool.chmod(0o755)
                r = subprocess.run([str(tool), str(token), snapshot],
                                   env={**self.env, "TEST_MUTATION_MARKER": str(marker)},
                                   text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(r.returncode, 0 if unsafe else 1, r.stderr)
                self.assertEqual(marker.exists(), unsafe)

    def test_cancel_during_absolute_grace_reaps_the_waiter_child(self):
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "30"
        token = self.hold_token(0, pid=self.dead_pid())
        before = (token / "owner").read_text()
        bindir = self.t / "absolute-bin"
        bindir.mkdir()
        marker = self.t / "absolute-child"
        shim = bindir / "python3"
        shim.write_text("#!/bin/bash\n"
                        'case "${4:-}" in *"remaining = deadline - time.time()"*) '
                        f'printf "%s\\n" "$$" > {shlex.quote(str(marker))} ;; esac\n'
                        f'exec {shlex.quote(sys.executable)} "$@"\n')
        shim.chmod(0o755)
        self.env["PATH"] = str(bindir) + os.pathsep + self.env["PATH"]
        waiter = self.start("shared", f"touch {self.t}/ran", "--wait", "40", "--status-lines")
        self.assertTrue(self.wait_for(marker), "bounded grace did not launch its absolute waiter")
        child_pid = int(marker.read_text().strip())
        end = time.monotonic() + HANG_S
        identity = ""
        while time.monotonic() < end:
            identity = subprocess.run(["ps", "-p", str(child_pid), "-o", "pid=,ppid=,lstart=,command="],
                                      text=True, capture_output=True, timeout=60).stdout
            if "remaining = deadline - time.time()" in identity:
                break
            time.sleep(0.02)
        self.assertIn("remaining = deadline - time.time()", identity)
        self.assertEqual([int(v) for v in identity.split(maxsplit=2)[:2]], [child_pid, waiter.pid])
        # PPID changes when a leaked child is reparented, so compare start+command without
        # PPID after cancellation. A new parent alone must not falsely certify child cleanup.
        def child_identity():
            return subprocess.run(["ps", "-p", str(child_pid), "-o", "pid=,lstart=,command="],
                                  text=True, capture_output=True, timeout=60).stdout

        owned_child = child_identity()
        try:
            waiter.terminate()
            self.assertEqual(waiter.wait(HANG_S), 130)
            end = time.monotonic() + 10
            while time.monotonic() < end:
                current = child_identity()
                if current != owned_child:
                    break
                time.sleep(0.02)
            self.assertNotEqual(current, owned_child, "Cancel leaked its exact absolute waiter child")
        finally:
            if child_identity() == owned_child:
                os.kill(child_pid, 15)  # only this positively owned fixture child, if an assertion fails
        self.assertEqual((token / "owner").read_text(), before)
        self.assertFalse((self.t / "ran").exists())

    @staticmethod
    def startup_budget_producer(source):
        return re.search(r'(STARTED=\$\(now\)\n.*?)\nif \[\[ "\$mode" == shared \]\]; then',
                         source, re.S).group(1)

    CROSSING_NOW = """
now() {
    local tick
    read -r tick < "$TEST_CLOCK_FILE"
    printf '%s\n' "$(( tick + 1 ))" > "$TEST_CLOCK_FILE"
    printf '%s\n' "$tick"
}
"""

    def test_bounded_budget_uses_receipt_origin_and_preserves_other_clocks(self):
        producer = self.startup_budget_producer(TOOL.read_text())
        fixed = 'deadline=$(( STARTED + wait_s ))'
        self.assertEqual(producer.count(fixed), 1, "bounded-origin mutant seam moved")
        for mode, status in (("shared", "1"), ("shared", "0"), ("exclusive", "0")):
            for drain in ("7", ""):
                with self.subTest(mode=mode, status=status, drain=drain):
                    clock = self.t / "clock"
                    clock.write_text("100\n")
                    script = self.CROSSING_NOW + '\nmode="$1"; STATUS_LINES="$2"; drain_s="$3"; wait_s=3\n'
                    script += producer + '\nprintf "%s %s %s\\n" "$STARTED" "$deadline" "$drain_deadline"\n'
                    r = subprocess.run(["/bin/bash", "-c", script, "budget", mode, status, drain],
                                       env={**self.env, "TEST_CLOCK_FILE": str(clock)},
                                       text=True, capture_output=True, timeout=HANG_S)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    bounded = mode == "shared" and status == "1"
                    # drain still samples now independently, with its explicit/default span.
                    drain_now = 101 if bounded else 102
                    self.assertEqual([int(v) for v in r.stdout.split()],
                                     [100, 103 if bounded else 104, drain_now + int(drain or "3")])
        clock.write_text("100\n")
        mutant = producer.replace(fixed, 'deadline=$(( $(now) + wait_s ))')
        script = self.CROSSING_NOW + '\nmode=shared; STATUS_LINES=1; drain_s=7; wait_s=3\n'
        script += mutant + '\nprintf "%s %s %s\\n" "$STARTED" "$deadline" "$drain_deadline"\n'
        r = subprocess.run(["/bin/bash", "-c", script],
                           env={**self.env, "TEST_CLOCK_FILE": str(clock)},
                           text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual([int(v) for v in r.stdout.split()], [100, 104, 109])
        print("BUDGET-CROSSING started=100 bounded=103 legacy=104 second-now-mutant=104", flush=True)

    def test_bounded_budget_refuses_a_due_beyond_receipt_budget_plus_step(self):
        source = TOOL.read_text()
        prefix = source.split("# Internal: one locked reclaim step", 1)[0]
        producer = self.startup_budget_producer(source)
        token = self.hold_token(0, pid=self.dead_pid())
        owner = (token / "owner").read_bytes()
        checksum = "".join(subprocess.check_output(["cksum"], input=owner, timeout=60).decode().split())
        pid = owner.decode().splitlines()[0][4:]
        snapshot = f"{pid}|0|{checksum}|102|{checksum}"
        for program, unsafe in ((producer, False), (producer.replace(
                'deadline=$(( STARTED + wait_s ))', 'deadline=$(( $(now) + wait_s ))'), True)):
            with self.subTest(unsafe=unsafe):
                clock = self.t / f"due-clock-{unsafe}"
                clock.write_text("100\n")
                marker = self.t / f"late-removal-{unsafe}"
                waited = self.t / f"wait-epoch-{unsafe}"
                script = prefix + self.CROSSING_NOW + '\nmode=shared; STATUS_LINES=1; drain_s=7; wait_s=3\n'
                script += program + """
now() { echo 102; }
GRACE_S=3
nap_until() { printf '%s\n' "$1" > "$TEST_WAIT_EPOCH"; return 0; }
with_reclaim_lock() { : > "$TEST_MUTATION_MARKER"; return 0; }
reclaim_dead_bounded "$1" "$deadline" "$2"
exit $?
"""
                tool = self.t / f"budget-due-{unsafe}"
                tool.write_text(script)
                tool.chmod(0o755)
                r = subprocess.run([str(tool), str(token), snapshot],
                                   env={**self.env, "TEST_CLOCK_FILE": str(clock),
                                        "TEST_MUTATION_MARKER": str(marker), "TEST_WAIT_EPOCH": str(waited)},
                                   text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(r.returncode, 0 if unsafe else 1, r.stderr)
                self.assertEqual(marker.exists(), unsafe)
                self.assertEqual(waited.read_text().strip(), "105" if unsafe else "103")
        print("BUDGET-DUE started=100 wait=3 step=1 due=105 fixed=refused mutant=authorized", flush=True)

    def controlled_admission_clock(self, name, epoch=100):
        # CROSSING_NOW above tests the budget producer, advancing on reads. Here the
        # full unmodified production tool needs a clock advanced only by its waits.
        # Keep real root/owner/flock/reclaim helpers; virtualize clock/wait executables.
        base = self.t / name
        bins = base / "bin"
        bins.mkdir(parents=True)
        clock, trace, driver = base / "epoch", base / "waits", base / "clock.py"
        clock.write_text(str(epoch))
        absolute = re.search(r"ABSOLUTE_NAP_PY='(.*?)'\nnap_until\(\)", TOOL.read_text(), re.S)
        self.assertIsNotNone(absolute, "absolute-wait seam moved")
        driver.write_text(r"""import os, sys

clock_path, trace_path = os.environ['TEST_CLOCK_FILE'], os.environ['TEST_WAIT_TRACE']
def current():
    with open(clock_path, 'r') as f:
        return float(f.read())
def advance(seconds, kind):
    sec = float(seconds)
    before = current()
    after = before + sec
    tmp = f"{clock_path}.{os.getpid()}.tmp"
    with open(tmp, 'w') as f:
        f.write(repr(after))
    os.replace(tmp, clock_path)
    with open(trace_path, 'a') as output:
        output.write(f'{{"kind": "{kind}", "before": {before!r}, "after": {after!r}, "seconds": {sec!r}}}\n')
if sys.argv[1] == 'date':
    if sys.argv[2:] == ['+%s']: print(int(current()))
    elif sys.argv[2:] == ['-u', '+%Y-%m-%dT%H:%M:%SZ']: print('1970-01-01T00:01:40Z')
    else: raise SystemExit(91)
elif sys.argv[1] == 'relative': advance(sys.argv[2], 'relative')
elif sys.argv[1] == 'absolute':
    import types
    # Execute the ACTUAL production wait body against a virtual time module.
    # Skipping its sleep/check must not be hidden by a shim that always advances.
    program, due = sys.argv[2:]
    fake = types.ModuleType('time')
    fake.time = current
    fake.sleep = lambda seconds: advance(seconds, 'absolute')
    sys.modules['time'] = fake
    sys.argv = ['-c', due]
    exec(compile(program, '<production-absolute-wait>', 'exec'), {})
else: raise SystemExit(91)
""")
        programs = {
            "date": r"""#!/bin/bash
if [[ "$#" == 1 && "$1" == "+%s" ]]; then
    raw=""
    read -r raw < "$TEST_CLOCK_FILE" || [[ -n "$raw" ]] || exit 91
    if [[ "$raw" =~ ^(0|[1-9][0-9]*)(\.[0-9]+)?$ ]]; then
        printf '%s\n' "${raw%%.*}"
        exit 0
    fi
    exec "$TEST_REAL_PYTHON" -I -S "$TEST_CLOCK_DRIVER" date "$@"
elif [[ "$#" == 2 && "$1" == "-u" && "$2" == "+%Y-%m-%dT%H:%M:%SZ" ]]; then
    printf '1970-01-01T00:01:40Z\n'
    exit 0
fi
exit 91
""",
            "sleep": '#!/bin/bash\nexec "$TEST_REAL_PYTHON" -I -S "$TEST_CLOCK_DRIVER" relative "$@"\n',
            "python3": r"""#!/bin/bash
if [[ "$#" == 5 && "$3" == '-c' && "$4" == "$TEST_ABSOLUTE_NAP" ]]; then
    exec "$TEST_REAL_PYTHON" -I -S "$TEST_CLOCK_DRIVER" absolute "$4" "$5"
fi
exec "$TEST_REAL_PYTHON" "$@"
""",
        }
        for command, body in programs.items():
            script = bins / command
            script.write_text(body)
            script.chmod(0o755)
        return ({**self.env, "PATH": f"{bins}{os.pathsep}{self.env.get('PATH', '')}",
                 "TEST_CLOCK_FILE": str(clock), "TEST_WAIT_TRACE": str(trace),
                 "TEST_CLOCK_DRIVER": str(driver), "TEST_ABSOLUTE_NAP": absolute.group(1),
                 "TEST_REAL_PYTHON": sys.executable}, trace)

    def test_grace_equal_to_bound_still_reclaims_within_one_start(self):
        # Keep grace=wait=3 and required success. Startup speed is not a precondition:
        # the fresh death is observed at epoch100, so its full grace is due at103.
        # The prior-observation control also rejects restarting this owner's grace.
        import json
        self.env["NS_BOOT_LOCK_GRACE_S"] = "3"
        self.hold_token(1)
        self.hold_token(2)
        for name, prior_since, due in (("fresh", None, 103), ("persisted", 99, 102)):
            with self.subTest(origin=name):
                (self.t / "ran").unlink(missing_ok=True)
                token = self.hold_token(0, pid=self.dead_pid())
                if prior_since is not None:
                    checksum = "".join(subprocess.check_output(
                        ["cksum"], input=(token / "owner").read_bytes(), timeout=60).decode().split())
                    (token / "dead-since").write_text(f"{prior_since} {checksum}\n")
                env, trace = self.controlled_admission_clock(name)
                r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines", env=env)
                self.assertEqual(r.returncode, 0, r.stderr)
                lines = self.admission(r.stderr)
                self.assertEqual(lines[0], "[BOOT-ADMISSION] state=waiting reason=stale bound_s=3 max=3")
                self.assertRegex(lines[-1], r"^\[BOOT-ADMISSION\] state=admitted ")
                self.assertEqual(self.field(lines[-1], "waited_s"), due - 100)
                self.assertTrue(trace.exists(), "reclaim/payload bypassed the observed grace wait")
                self.assertEqual([json.loads(line) for line in trace.read_text().splitlines()],
                                 [dict(kind="absolute", before=100, after=due, seconds=due - 100)])
                self.assertTrue((self.t / "ran").exists())
                self.assertFalse(token.exists(), "admitted claim did not release")
                print(f"GRACE-CLOCK origin={name} wait=3 grace=3 waited={self.field(lines[-1], 'waited_s')} "
                      f"waits={trace.read_text().strip()} payload={(self.t / 'ran').exists()}", flush=True)

    def test_controlled_clock_preserves_live_holders(self):
        import json
        self.env["NS_BOOT_LOCK_GRACE_S"] = "3"
        tokens = [self.hold_token(k) for k in range(3)]
        owners = [(token / "owner").read_bytes() for token in tokens]
        env, trace = self.controlled_admission_clock("live")
        # Under the virtual clock, POLL_S=0.2 ran 15 full polling loops (~30 python3 +
        # 45 bash + 15 ps spawns) to cross --wait 3, exceeding HANG_S=60 under Contabo
        # fanout load (run 47343559330). POLL_S=1 executes 3 full relative polling
        # rounds (~3 s) without dropping any live-holder or timeout assertion.
        env["NS_BOOT_LOCK_POLL_S"] = "1"
        r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines", env=env)
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertEqual(self.admission(r.stderr)[-1],
                         "[BOOT-ADMISSION] state=timeout reason=shared-cap waited_s=3 bound_s=3")
        self.assertFalse((self.t / "ran").exists())
        waits = [json.loads(line) for line in trace.read_text().splitlines()]
        self.assertTrue(waits, "live-holder control never reached its polling lane")
        self.assertEqual({wait["kind"] for wait in waits}, {"relative"})
        self.assertEqual([(token / "owner").read_bytes() for token in tokens], owners)
        print(f"GRACE-CLOCK live-holders=3 waited=3 relative-polls={len(waits)} payload=False", flush=True)

    def test_controlled_clock_date_and_sleep_shims_preserve_formatting(self):
        import json
        env, trace = self.controlled_admission_clock("shim-edge", epoch=100)
        clock = Path(env["TEST_CLOCK_FILE"])
        for raw, expected in (("100", "100"), ("102.99999999999999", "102"),
                              ("0.9", "0"), ("-0.5", "0"), ("1e2", "100")):
            with self.subTest(raw=raw):
                clock.write_text(raw)
                r = subprocess.run(["date", "+%s"], env=env, text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(r.stdout.strip(), expected)
        iso = subprocess.run(["date", "-u", "+%Y-%m-%dT%H:%M:%SZ"], env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(iso.returncode, 0, iso.stderr)
        self.assertEqual(iso.stdout.strip(), "1970-01-01T00:01:40Z")
        bad = subprocess.run(["date", "+%Y"], env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(bad.returncode, 91)
        clock.write_text("100")
        slp = subprocess.run(["sleep", "0.2"], env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(slp.returncode, 0, slp.stderr)
        self.assertEqual([json.loads(line) for line in trace.read_text().splitlines()],
                         [dict(kind="relative", before=100.0, after=100.2, seconds=0.2)])

    def test_batched_sweep_classifies_mixed_holders_and_boundaries(self):
        # token0: live holder; token1: dead holder (both normal batch ps and >INT_MAX fallback);
        # token2: ownerless at exact unattributed boundary (fresh); token3: ownerless 1s past boundary (old);
        # token4: absent.
        for label, dead_pid in (("batch-dead", self.dead_pid()), ("oversized-pid-fallback", 9999999999)):
            with self.subTest(case=label):
                shared = self.t / "shared"
                shutil.rmtree(shared, ignore_errors=True)
                shared.mkdir(parents=True)
                self.hold_token(0, pid=os.getpid())
                self.hold_token(1, pid=dead_pid)
                t2 = shared / "token2"; t2.mkdir(); os.utime(t2, (940, 940))
                t3 = shared / "token3"; t3.mkdir(); os.utime(t3, (939, 939))
                r = subprocess.run([str(TOOL), "__lockfs", "sweep", str(shared), "5", "60", "1000"],
                                   env=self.env, text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(r.returncode, 0, r.stderr)
                rows = [line.split("|", 2) for line in r.stdout.splitlines()]
                self.assertEqual([(k, state) for k, state, _ in rows],
                                 [("1", "DEAD"), ("3", "UNATTRIBUTED-OLD"), ("4", "ABSENT")])
                dead_fields = rows[0][2].split("|")
                self.assertEqual(dead_fields[0], str(dead_pid))
                self.assertTrue(dead_fields[2], "dead token snapshot missing checksum")

    def test_step_aside_after_grace_reclaim_checks_updated_clock(self):
        # Regression: when an exclusive lock appears during a dead-token grace sleep,
        # claim_token returns 4 (step-aside) after reclaim_dead_bounded finishes. The
        # deadline check must read the post-grace clock instead of sleeping POLL_S extra.
        import json
        self.env["NS_BOOT_LOCK_GRACE_S"] = "3"
        self.env["NS_BOOT_LOCK_POLL_S"] = "5"
        self.hold_token(0, pid=self.dead_pid())
        self.hold_token(1)
        self.hold_token(2)
        holder = subprocess.Popen(["sleep", "60"])
        self.procs.append(holder)
        env, trace = self.controlled_admission_clock("step-aside")
        driver = Path(env["TEST_CLOCK_DRIVER"])
        lock_dir = self.t / "lock"
        hook = (
            f"    os.makedirs({str(lock_dir)!r}, exist_ok=True)\n"
            f"    with open({str(lock_dir / 'owner')!r}, 'w') as _f:\n"
            f"        _f.write('pid={holder.pid}\\npurpose=gate\\nmode=exclusive\\n')\n"
        )
        driver.write_text(driver.read_text().replace(
            "    exec(compile(program, '<production-absolute-wait>', 'exec'), {})",
            "    exec(compile(program, '<production-absolute-wait>', 'exec'), {})\n" + hook,
        ))
        r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines", env=env)
        self.assertEqual(r.returncode, 76, r.stderr)
        lines = self.admission(r.stderr)
        self.assertEqual(lines[-1],
                         "[BOOT-ADMISSION] state=timeout reason=exclusive waited_s=3 bound_s=3")
        waits = [json.loads(line) for line in trace.read_text().splitlines()]
        self.assertEqual(waits, [dict(kind="absolute", before=100.0, after=103.0, seconds=3.0)])
        self.assertFalse((self.t / "ran").exists())

    def test_retry_finishes_the_grace_a_refused_start_began(self):
        # (b) across starts: the first start cannot finish a 6 s grace inside its 1 s bound and
        # is refused; the dead-since record lets the Retry finish it instead of restarting it.
        # Whole-second clocks: the Retry starts at least 2 s after the recorded start, so the
        # recorded grace ends inside its 4 s bound (plus one step), while a grace restarted
        # by the Retry (6 s) cannot -- that is the mutant this test exists to kill.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "6"
        dead = self.hold_token(0, pid=self.dead_pid())
        self.hold_token(1)
        self.hold_token(2)
        first = self.run_shared("--wait", "1", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(first.returncode, 76, first.stderr)
        self.assertRegex(self.admission(first.stderr)[-1], r"state=timeout reason=stale ")
        record = dead / "dead-since"
        self.assertTrue(record.is_file())
        since = int(record.read_text().split()[0])
        while time.time() < since + 2:
            time.sleep(0.1)
        retry = self.run_shared("--wait", "4", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(retry.returncode, 0, retry.stderr)
        self.assertTrue((self.t / "ran").exists())

    def test_dead_since_never_outlives_a_change_of_holder(self):
        # A record left by an older dead holder must not shorten a NEW dead holder's grace.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "4"
        token = self.hold_token(0, pid=self.dead_pid())
        (token / "dead-since").write_text("1 0000\n")   # ancient, but for another owner
        self.hold_token(1)
        self.hold_token(2)
        r = self.run_shared("--wait", "1", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertTrue(token.is_dir())

    def test_an_unremovable_dead_token_is_tried_once_per_start(self):
        # N1: the do-not-recheck memo. Without it every pass re-attempts the removal.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        log = self.rm_shim()
        token = self.unremovable_dead_token(0)
        self.hold_token(1)
        self.hold_token(2)
        r = self.run_shared("--wait", "4", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        attempts = [l for l in log.read_text().splitlines() if l == str(token)] if log.exists() else []
        self.assertEqual(len(attempts), 1, attempts)

    def test_a_remembered_dead_slot_retaken_by_a_live_holder_is_never_taken(self):
        # N2: the memo must only skip work, never treat the slot as free. A live holder that
        # takes the slot after we gave up on its dead predecessor keeps it; the cap holds.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        log = self.rm_shim()
        token = self.unremovable_dead_token(0)
        self.hold_token(1)
        self.hold_token(2)
        waiter = self.start("shared", f"touch {self.t}/ran", "--wait", "6", "--refuse-rc", "76",
                            "--status-lines")
        deadline = time.monotonic() + HANG_S
        while time.monotonic() < deadline and not (log.exists() and str(token) in log.read_text()):
            time.sleep(0.05)
        self.assertTrue(log.exists() and str(token) in log.read_text(), "no removal was attempted")
        live = subprocess.Popen(["sleep", "60"])
        self.procs.append(live)
        token.chmod(0o755)
        shutil.rmtree(token)
        token.mkdir()
        owner = f"pid={live.pid}\npurpose=live holder\nmode=shared\n"
        (token / "owner").write_text(owner)
        try:
            self.assertEqual(waiter.wait(HANG_S), 76, waiter.stderr.read())
        except subprocess.TimeoutExpired:
            self.fail("the waiter outlived its bound")
        self.assertFalse((self.t / "ran").exists(), "admitted beyond the cap")
        self.assertEqual((token / "owner").read_text(), owner)

    def lose_first_claim(self):
        """A python3 shim that creates the first token it is asked to claim just before the real
        claim runs: a deterministic stand-in for another starter winning the race (EEXIST)."""
        bindir = self.t / "racebin"
        bindir.mkdir()
        real = shutil.which("python3")
        flag = self.t / "raced"
        (bindir / "python3").write_text(
            "#!/bin/bash\n"
            f'case "${{5:-}}:${{6:-}}" in claim:*/token*) if [ ! -e {shlex.quote(str(flag))} ]; then '
            f'touch {shlex.quote(str(flag))}; mkdir -p "$6"; fi ;; esac\n'
            f'exec {shlex.quote(real)} "$@"\n')
        (bindir / "python3").chmod(0o755)
        self.env["PATH"] = f"{bindir}{os.pathsep}{self.env['PATH']}"
        return flag

    def test_a_lost_race_for_a_free_slot_waits_instead_of_dying(self):
        # Third review: `claim_rc=$?` after an else-less `if` read 0, so losing a race for the
        # free slot exited 2 ("strict mkdir failed (status 0)"). Losing must mean "taken": wait.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        flag = self.lose_first_claim()
        r = self.run_shared("--wait", "1", "--refuse-rc", "76", "--status-lines")
        self.assertTrue(flag.exists(), "the race was never staged")
        self.assertNotIn("strict mkdir failed", r.stderr)
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertRegex(self.admission(r.stderr)[-1], r"state=timeout reason=shared-cap ")
        self.assertFalse((self.t / "ran").exists())

    def test_the_cli_path_also_treats_a_lost_race_as_taken(self):
        # The claim step is shared, so the unbounded path gets the same contract.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.lose_first_claim()
        r = self.run_shared("--wait", "1")
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertNotIn("strict mkdir failed", r.stderr)

    def race(self, cap, starters, wait=str(ADMIT_S), hold="0.3"):
        """`starters` simultaneous bounded starts; returns (return codes, max concurrent)."""
        self.env["NS_BOOT_SHARED_MAX"] = str(cap)
        running = self.t / "running"
        running.mkdir(exist_ok=True)
        counts = self.t / "counts"
        body = (f'touch {running}/$$; ls {running} | wc -l >> {counts}; sleep {hold}; rm {running}/$$')
        procs = [subprocess.Popen([str(TOOL), "shared", "--wait", wait, "--refuse-rc", "76",
                                   "--status-lines", "--", "bash", "-c", body],
                                  env=self.env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                 for _ in range(starters)]
        self.procs.extend(procs)
        rcs, errs = self.collect_racers(procs)
        peak = max(int(x) for x in counts.read_text().split()) if counts.exists() else 0
        return rcs, peak, errs

    def collect_racers(self, procs):
        # Reap each exact child promptly: a safe release refusal can leave its
        # claim behind, and ps -p still calls an unreaped zombie LIVE. Waiting
        # for an earlier contender first would manufacture its admission timeout.
        # Preserve launch order in diagnostics; this does not relax the cap or
        # prove why a historical release refused to remove its claim (#3059).
        with ThreadPoolExecutor(max_workers=len(procs)) as collectors:
            # Racers may legitimately wait up to their admission bound (ADMIT_S in race()).
            pending = [collectors.submit(proc.communicate, timeout=ADMIT_S + HANG_S) for proc in procs]
            try:
                output = [future.result() for future in pending]
            except subprocess.TimeoutExpired:
                self.fail("a racing starter outlived its bound")
        return [proc.returncode for proc in procs], [stderr for _, stderr in output]

    def test_race_collection_reaps_a_later_winner_after_release_refusal(self):
        import fcntl
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        running, counts = self.overlap_payload()
        ready, done = self.t / "winner-ready", self.t / "winner-done"
        prefix = f'touch {running}/$$; ls {running} | wc -l >> {counts}; '
        winner = self.start("shared", prefix + f'touch {ready}; '
                            f'while [ ! -e {done} ]; do sleep 0.02; done; sleep 0.5; rm {running}/$$',
                            "--wait", "20", "--refuse-rc", "76", "--status-lines")
        fd = None
        try:
            self.assertTrue(self.wait_for(ready), "winner payload never started")
            token = self.t / "shared/token0"
            owner, inode = (token / "owner").read_text(), token.stat().st_ino
            body = prefix + f'sleep 0.5; rm {running}/$$'
            # A real, test-owned flock makes the unchanged release refuse. Never
            # remove the residual token: production reclaim must authenticate it.
            fd = self.lock_dir(token)
            done.touch()
            end, state = time.monotonic() + HANG_S, ""
            while time.monotonic() < end:
                state = subprocess.check_output(["ps", "-p", str(winner.pid), "-o", "stat="],
                                                text=True, timeout=60).strip()
                if state.startswith("Z"):
                    break
                time.sleep(0.02)
            self.assertTrue(state.startswith("Z"), "winner was not observed exited but unreaped")
            self.assertEqual(token.stat().st_ino, inode)
            self.assertEqual((token / "owner").read_text(), owner)
            # Start waiter deadlines only after the intentional winner linger and
            # zombie observation; that staging is not admission work. The winner
            # stays unreaped and its exact claim remains,
            # so a serial collector still blocks its first waiter on that zombie.
            waiters = [self.start("shared", body, "--wait", "20", "--refuse-rc", "76",
                                  "--status-lines") for _ in range(2)]
            fcntl.flock(fd, fcntl.LOCK_UN)
            # Put a waiting child first, as in the historical failing collection.
            rcs, errs = self.collect_racers([waiters[0], winner, waiters[1]])
            self.assertEqual(rcs, [0, 0, 0], "\n".join(errs))
            self.assertIn("its exact claim could not be verified or removed", errs[1])
            self.assertEqual(self.peak_of(counts), 1, "two payloads ran at once under cap 1")
        finally:
            done.touch()
            if fd is not None:
                fcntl.flock(fd, fcntl.LOCK_UN)

    def test_overlap_oracle_rejects_a_controlled_wrong_capacity(self):
        # Deliberately admit three under cap 3, then apply the cap-1 judge. This
        # is an oracle control, not a mutation or claim about production capacity.
        self.env["NS_BOOT_SHARED_MAX"] = "3"
        running, counts = self.overlap_payload()
        done = self.t / "overlap-control-done"
        body = (f'touch {running}/$$; ls {running} | wc -l >> {counts}; '
                f'while [ ! -e {done} ]; do sleep 0.02; done; rm {running}/$$')
        procs = [self.start("shared", body, "--wait", "20", "--refuse-rc", "76",
                            "--status-lines") for _ in range(3)]
        try:
            end = time.monotonic() + HANG_S
            while time.monotonic() < end and len(list(running.iterdir())) != 3:
                time.sleep(0.02)
            self.assertEqual(len(list(running.iterdir())), 3, "overlap control did not become live")
        finally:
            done.touch()
        rcs, errs = self.collect_racers(procs)
        self.assertEqual(rcs, [0, 0, 0], "\n".join(errs))
        peak = self.peak_of(counts)
        # A blind observer's zero must fail, not masquerade as rejected overlap.
        self.assertGreater(peak, 1, "overlap control did not measure real overlap")
        with self.assertRaises(AssertionError):
            self.assertEqual(peak, 1, "two payloads ran at once under cap 1")

    def test_simultaneous_starts_never_die_and_never_exceed_the_cap(self):
        for cap in (1, 3):
            with self.subTest(cap=cap):
                rcs, peak, errs = self.race(cap, starters=6)
                self.assertEqual(rcs, [0] * 6, "\n".join(e for e in errs if "strict mkdir" in e))
                self.assertLessEqual(peak, cap)
                shutil.rmtree(self.t / "running", ignore_errors=True)
                (self.t / "counts").unlink(missing_ok=True)

    def test_two_waiters_reclaiming_one_dead_token_one_wins_one_waits(self):
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        self.hold_token(0, pid=self.dead_pid())
        # ADMIT_S, not 10 s: CI admitted the winner at waited_s=14 and timed the loser out at 13
        # (run 46693850016 attempt 1). "One waits" is proven by rc 0 plus peak 1, not by speed.
        rcs, peak, errs = self.race(1, starters=2, hold="1")
        self.assertEqual(rcs, [0, 0], "\n".join(errs))
        self.assertEqual(peak, 1)

    def overlap_payload(self):
        """WHAT `peak` COUNTS: each payload, once admitted, creates running/<its pid>, appends how
        many such markers exist, and removes its own just before it exits; the wrapper releases
        the token only after that. A count of 2 therefore means two payloads were running at the
        same instant, each under an admission: a true double admission, not a token-directory or
        reclaim-window artifact. It is a lower bound (a marker removed between another's create
        and count is missed)."""
        running = self.t / "running"
        running.mkdir(exist_ok=True)
        return running, self.t / "counts"

    @staticmethod
    def peak_of(counts):
        return max(int(x) for x in counts.read_text().split()) if counts.exists() else 0

    BATCH_LOCK_LINE = '        fcntl.flock(d, fcntl.LOCK_EX | fcntl.LOCK_NB)'

    def unlocked_tool(self):
        text = TOOL.read_text()
        self.assertEqual(text.count(self.BATCH_LOCK_LINE), 2, "reclaim/release flock seams moved")
        tool = self.t / "unlocked" / "ns-boot-lock.sh"
        tool.parent.mkdir()
        text = text.replace(self.BATCH_LOCK_LINE, '        pass  # unlocked control')
        identity = """            pause_before_remove()
            if not same_directory(d, path):
                sys.exit(1)
"""
        self.assertEqual(text.count(identity), 1)
        text = text.replace(identity, "            pause_before_remove()\n")
        # Restore the historical full-path remover as well as removing flock: the new
        # FD/inode barrier independently prevents stale traversal even without flock.
        text = text.replace("            remove_directory(d, path)", "            import shutil; shutil.rmtree(path)")
        tool.write_text(text)
        tool.chmod(0o755)
        return tool

    def rendezvous_tool(self, tool):
        """Keep the real reclaim boundary, with fail-closed waits and a lock witness."""
        text = tool.read_text()
        pause = """    for _ in range(300):
        if os.path.exists(release):
            break
        time.sleep(0.1)
"""
        self.assertEqual(text.count(pause), 1, "reclaim pause seam moved")
        # The production test hook silently continues after 30 seconds. A slow
        # fixture must fail instead of allowing an unobserved removal to proceed.
        text = text.replace(pause, f"""    deadline = time.monotonic() + {HANG_S}
    # Once staging is scored, a later authenticated reclaim must not park at
    # an unenumerated PID marker (e.g. after a safe release refusal).
    while not os.path.exists(release) and not os.path.exists(os.path.join(hook, "staging-finished")):
        if time.monotonic() >= deadline:
            raise RuntimeError("reclaim test rendezvous expired")
        time.sleep(0.02)
""")
        if self.BATCH_LOCK_LINE in text:
            self.assertEqual(text.count(self.BATCH_LOCK_LINE), 2)
            # Observe the reclaim flock's real EWOULDBLOCK, not the later release
            # flock. The other helper remains parked inside this critical section.
            text = text.replace(self.BATCH_LOCK_LINE, """        try:
            fcntl.flock(d, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            if action != "mark-dead":
                hook = os.environ["NS_BOOT_LOCK_TEST_PAUSE_DIR"]
                with open(os.path.join(hook, "contended.%d" % os.getpid()), "w"):
                    pass
            raise
""".rstrip(), 1)
        staged = self.t / "rendezvous" / "ns-boot-lock.sh"
        staged.parent.mkdir()
        staged.write_text(text)
        staged.chmod(0o755)
        return staged

    def stage_stale_verify(self, tool, *extra, unlocked=False, payload_delay=None):
        """Stop each reclaimer of one dead token between its re-verify and its rm (the test hook);
        rendezvous both unlocked helpers there (or witness actual lock contention), release the
        first and observe its payload before releasing the stale second. Returns (peak, paused
        reclaimers). CI run 47961749482 observed stopped=2 but peak=1: the old fixed sleeps
        could release payloads before a slow second helper/payload joined them."""
        tool = self.rendezvous_tool(tool)
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        hook = self.t / "hook"
        hook.mkdir()
        self.env["NS_BOOT_LOCK_TEST_HOOKS"] = "1"
        self.env["NS_BOOT_LOCK_TEST_PAUSE_DIR"] = str(hook)
        self.hold_token(0, pid=self.dead_pid())
        running, counts = self.overlap_payload()
        done = self.t / "done"
        body = (f'touch {running}/$$; ls {running} | wc -l >> {counts}; '
                f'while [ ! -e {done} ]; do sleep 0.05; done; rm {running}/$$')
        if payload_delay is not None:
            body = f'sleep {payload_delay}; ' + body
        procs = []
        for _ in range(2):
            # ADMIT_S + HANG_S, not ADMIT_S: the test holds the first payload open across
            # staging waits (bounded by HANG_S) before done.touch(); under heavy CPU load that
            # staging latency must not consume the second reclaimer's ADMIT_S wait budget.
            # Exclusivity is asserted via `peak` and `stopped`, not wall time.
            p = subprocess.Popen([str(tool), "shared", "--wait", str(ADMIT_S + HANG_S), "--refuse-rc", "76", *extra,
                                  "--", "bash", "-c", body], env=self.env, text=True,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.procs.append(p)
            procs.append(p)

        def paused():
            return sorted(p.name.split(".")[1] for p in hook.glob("paused.*"))
        def await_witness(predicate, message):
            end = time.monotonic() + HANG_S
            while time.monotonic() < end:
                if predicate():
                    return
                self.assertTrue(all(p.poll() is None for p in procs),
                                "a staged contender exited before " + message)
                time.sleep(0.02)
            self.fail(message)

        try:
            await_witness(lambda: len(paused()) >= (2 if unlocked else 1),
                          "reclaimers did not reach the removal rendezvous")
            if not unlocked:
                await_witness(lambda: any(hook.glob("contended.*")),
                              "second reclaimer never contended on the held token lock")
            first = paused()[0]
            (hook / f"go.{first}").touch()
            await_witness(lambda: counts.exists() and bool(counts.read_text().strip()),
                          "first reclaimer's payload never ran")
            for pid in paused():
                if pid != first:
                    (hook / f"go.{pid}").touch()
            if unlocked:
                # Both payload markers must coexist BEFORE done can release either.
                await_witness(lambda: self.peak_of(counts) == 2,
                              "stale unlocked remover never produced overlapping payloads")
            stopped = len(paused())
        finally:
            (hook / "staging-finished").touch()
            done.touch()
            for pid in paused():
                (hook / f"go.{pid}").touch()
        rcs, errs = self.collect_racers(procs)
        self.assertEqual(rcs, [0, 0], "\n".join(errs))
        return self.peak_of(counts), stopped

    def test_a_verify_cannot_go_stale_before_its_removal(self):
        peak, stopped = self.stage_stale_verify(TOOL, "--status-lines")
        self.assertEqual(peak, 1, "two payloads ran at once under cap 1")
        self.assertEqual(stopped, 1, "two reclaimers passed the re-verify of one dead token")

    def test_the_cli_reclaim_cannot_go_stale_before_its_removal(self):
        # The unbounded path's reclaim_if_dead had the same window (since #2216).
        peak, stopped = self.stage_stale_verify(TOOL)
        self.assertEqual(peak, 1, "two payloads ran at once under cap 1")
        self.assertEqual(stopped, 1, "two reclaimers passed the re-verify of one dead token")

    def test_control_without_the_lock_the_staged_race_double_admits(self):
        # The same staging against this script with only the flock removed: the witness must see
        # the CI failure, or the two tests above prove nothing.
        peak, stopped = self.stage_stale_verify(self.unlocked_tool(), "--status-lines", unlocked=True)
        self.assertEqual(stopped, 2)
        self.assertEqual(peak, 2)

    def test_staged_unlocked_race_waits_for_a_slow_second_payload(self):
        # Controlled latency exceeds the removed 3-second observation sleep. This
        # does not change admission deadlines: overlap, not elapsed time, is scored.
        peak, stopped = self.stage_stale_verify(
            self.unlocked_tool(), "--status-lines", unlocked=True, payload_delay=4)
        self.assertEqual((peak, stopped), (2, 2))

    def stress_reclaimers(self, cap, reclaimers, rounds):
        # One dead token (slot 0); every other slot is held live by this test process for the
        # whole round, so exactly one payload may run at a time whatever the cap: peak must be 1.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        for r in range(rounds):
            with self.subTest(cap=cap, reclaimers=reclaimers, round=r):
                shutil.rmtree(self.t / "shared", ignore_errors=True)
                self.hold_token(0, pid=self.dead_pid())
                for k in range(1, cap):
                    self.hold_token(k)
                rcs, peak, errs = self.race(cap, starters=reclaimers, hold="0.5")
                self.assertEqual(rcs, [0] * reclaimers, "\n".join(errs))
                self.assertEqual(peak, 1, "two reclaimers of one dead token ran at once")
                shutil.rmtree(self.t / "running", ignore_errors=True)
                (self.t / "counts").unlink(missing_ok=True)

    def test_reclaimers_of_one_dead_token_never_run_together(self):
        # All reclaimers wake from the same persisted dead-since, the CI interleaving's trigger.
        self.stress_reclaimers(1, 2, rounds=3)
        self.stress_reclaimers(1, 3, rounds=2)
        self.stress_reclaimers(3, 2, rounds=2)
        self.stress_reclaimers(3, 3, rounds=2)

    def test_a_live_pid_we_may_not_signal_is_never_reclaimed(self):
        # pid 1 belongs to root: `kill -0 1` fails with EPERM for us, which must read as alive.
        if os.geteuid() == 0:
            self.skipTest("root may signal pid 1, so EPERM cannot be staged")
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        token = self.hold_token(0, pid=1)
        r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertTrue((token / "owner").is_file())
        self.assertFalse((self.t / "ran").exists())

    def test_no_owner_checksum_means_no_reclaim(self):
        # Fail closed: with no usable cksum every owner would look "unchanged".
        bindir = self.t / "nocksum"
        bindir.mkdir()
        (bindir / "cksum").write_text("#!/bin/sh\nexit 127\n")
        (bindir / "cksum").chmod(0o755)
        self.env["PATH"] = f"{bindir}{os.pathsep}{self.env['PATH']}"
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        token = self.hold_token(0, pid=self.dead_pid())
        r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertTrue(token.is_dir())

    def lock_dir(self, path):
        """Hold the reclaim lock on a token directory, as a reclaimer mid-removal would."""
        import fcntl
        fd = os.open(path, os.O_RDONLY)
        self.addCleanup(os.close, fd)
        fcntl.flock(fd, fcntl.LOCK_EX)
        return fd

    def test_a_reclaimer_that_finds_the_lock_busy_waits_instead_of_dying(self):
        # Neither remove the token nor exit with an error; reclaim it once the lock is free.
        import fcntl
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        for extra in (("--status-lines",), ()):
            with self.subTest(extra=extra):
                shutil.rmtree(self.t / "shared", ignore_errors=True)
                token = self.hold_token(0, pid=self.dead_pid())
                fd = self.lock_dir(token)
                r = self.run_shared("--wait", "3", "--refuse-rc", "76", *extra)
                self.assertEqual(r.returncode, 76, r.stderr)
                self.assertTrue(token.is_dir())
                self.assertNotIn("reclaimed", r.stderr)
                fcntl.flock(fd, fcntl.LOCK_UN)
                r = self.run_shared("--wait", "30", "--refuse-rc", "76", *extra)
                self.assertEqual(r.returncode, 0, r.stderr)

    def test_the_dead_since_record_is_written_only_under_the_lock(self):
        # A record written beside a reclaimer's rm -rf can fail that removal (ENOTEMPTY) and leave
        # an ownerless directory holding the slot for ~16 min; under the lock it cannot.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "30"
        token = self.hold_token(0, pid=self.dead_pid())
        self.hold_token(1)
        self.hold_token(2)
        self.lock_dir(token)
        r = self.run_shared("--wait", "1", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertEqual(sorted(p.name for p in token.iterdir()), ["owner"])

    def test_planted_non_directories_are_never_followed_or_blocked_on(self):
        # No lock file is ever created in the shared root, and a token path that is a symlink,
        # fifo or file is not followed, written through, removed through, or opened blocking.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        shared = self.t / "shared"
        outside = self.t / "outside"
        outside.mkdir()
        victim = outside / "victim"
        victim.mkdir()
        (victim / "owner").write_text(f"pid={self.dead_pid()}\npurpose=planted\nmode=shared\n")
        cases = {
            "symlink-to-dead-dir": lambda p: p.symlink_to(victim),
            "dangling-symlink": lambda p: p.symlink_to(outside / "would-be-created"),
            "fifo": lambda p: os.mkfifo(p),
            "file": lambda p: p.write_text("x"),
        }
        for name, plant in cases.items():
            with self.subTest(name):
                shutil.rmtree(shared, ignore_errors=True)
                shared.mkdir()
                plant(shared / "token0")
                for extra in (("--status-lines",), ()):
                    r = self.run_shared("--wait", "3", "--refuse-rc", "76", *extra, timeout=30)
                    self.assertEqual(r.returncode, 76, r.stderr)
                self.assertTrue(os.path.lexists(shared / "token0"))
                self.assertEqual(sorted(p.name for p in shared.iterdir()), ["token0"])
                self.assertEqual(sorted(p.name for p in victim.iterdir()), ["owner"])
                self.assertFalse((outside / "would-be-created").exists())

    def test_an_unreadable_dead_token_fails_closed(self):
        # Another account's token we may enter but not list (mode 0711 here): no lock, no reclaim.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        token = self.hold_token(0, pid=self.dead_pid())
        token.chmod(0o311)  # TemporaryDirectory's cleanup restores permissions
        r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        self.assertTrue((token / "owner").exists())

    def test_release_never_removes_a_token_it_no_longer_owns(self):
        # Defense in depth: if our token were reclaimed and re-claimed by another holder, our exit
        # must leave the new holder's token in place.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        other = subprocess.Popen(["sleep", "60"])
        self.procs.append(other)
        token = self.t / "shared" / "token0"
        body = f"printf 'pid={other.pid}\\npurpose=new holder\\nmode=shared\\n' > {token}/owner"
        r = subprocess.run([str(TOOL), "shared", "--wait", "5", "--", "bash", "-c", body],
                           env=self.env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(token.is_dir(), "release removed another holder's token")
        self.assertIn(f"pid={other.pid}", (token / "owner").read_text())
        self.assertIn("owner record is no longer this process's", r.stderr)

    def test_the_pause_hook_needs_both_test_markers(self):
        # Inertness, directly: with either marker alone no pause file is ever created.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        hook = self.t / "hook"
        hook.mkdir()
        for markers in ({"NS_BOOT_LOCK_TEST_PAUSE_DIR": str(hook)}, {"NS_BOOT_LOCK_TEST_HOOKS": "1"}):
            with self.subTest(markers=sorted(markers)):
                shutil.rmtree(self.t / "shared", ignore_errors=True)
                self.hold_token(0, pid=self.dead_pid())
                env = {k: v for k, v in self.env.items() if not k.startswith("NS_BOOT_LOCK_TEST_")}
                r = self.run_shared("--wait", "40", "--status-lines", env={**env, **markers})
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(list(hook.iterdir()), [])
                # The pause hook pauses for 30s. Asserting waited_s < 25 proves the pause
                # hook was not invoked, while accommodating multi-second process fork/exec jitter
                # under parallel CI runner load (e.g. Contabo 4-job fanout).
                self.assertLess(self.field(self.admission(r.stderr)[-1], "waited_s"), 25)

    FUTURE_CLAMP_LINE = '    [[ "$since" =~ ^[0-9]+$ ]] && (( since > $(now) )) && since="$(now)"\n'

    def stage_future_dead_since(self, grace="2"):
        """Slot 0 dead with a dead-since record an hour ahead (a clock stepped back); slots 1-2
        held live, so slot 0 is the only way in."""
        shutil.rmtree(self.t / "shared", ignore_errors=True)
        (self.t / "ran").unlink(missing_ok=True)
        self.env["NS_BOOT_LOCK_GRACE_S"] = grace
        token = self.hold_token(0, pid=self.dead_pid())
        self.hold_token(1)
        self.hold_token(2)
        owner_sum = subprocess.run(["cksum"], input=(token / "owner").read_text(), capture_output=True,
                                   text=True, timeout=HANG_S).stdout.replace(" ", "").replace("\t", "").strip()
        (token / "dead-since").write_text(f"{int(time.time()) + 3600} {owner_sum}\n")

    def test_a_dead_since_from_the_future_does_not_hold_the_slot(self):
        # The bound is ADMIT_S, not 3 s. With 3 s, a runner that spent more than about 2 s
        # reaching the reclaim decision found the 2 s grace could not finish inside the bound
        # and refused 76 (CI run 46671581311 attempt 1; reproduced with a +3 s controlled clock
        # skew, #3597). The regression this guards (the record honoured) would hold the slot
        # for 3600 s, far past ADMIT_S, so it still fails here; the clamp mutant below proves
        # this fixture sees it.
        self.stage_future_dead_since()
        r = self.run_shared("--wait", str(ADMIT_S), "--refuse-rc", "76", "--status-lines",
                            timeout=ADMIT_S + HANG_S)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((self.t / "ran").exists())

    # One bound for both arms of the clamp control below. With grace 0 the shipped script needs
    # no grace sleep, so it refuses only if reaching its first reclaim decision takes longer than
    # this (CI's worst whole admission measured 14 s). If that happens the control FAILS, so load
    # cannot make it pass vacuously; it can only make it flaky.
    CLAMP_CONTROL_WAIT_S = 30

    def test_control_without_the_clamp_a_future_dead_since_holds_the_slot(self):
        # Negative control for the test above, as a paired difference on one fixture and one
        # bound: the shipped script must admit, and a copy with only the future-record clamp
        # removed must refuse. A refusal alone is not evidence, because a slow runner also makes
        # the shipped script refuse a short bound (the #3597 flake), so the shipped arm is what
        # makes this discriminate.
        text = TOOL.read_text()
        self.assertEqual(text.count(self.FUTURE_CLAMP_LINE), 1, "future dead-since clamp moved")
        unclamped = self.t / "unclamped" / "ns-boot-lock.sh"
        unclamped.parent.mkdir()
        unclamped.write_text(text.replace(self.FUTURE_CLAMP_LINE, "    :  # clamp removed (control)\n"))
        unclamped.chmod(0o755)
        results = {}
        for name, tool in (("shipped", TOOL), ("unclamped", unclamped)):
            self.stage_future_dead_since(grace="0")
            r = subprocess.run([str(tool), "shared", "--wait", str(self.CLAMP_CONTROL_WAIT_S), "--refuse-rc", "76",
                                "--status-lines", "--", "bash", "-c", f"touch {self.t}/ran"],
                               env=self.env, text=True, capture_output=True,
                               timeout=self.CLAMP_CONTROL_WAIT_S + HANG_S)
            results[name] = (r.returncode, (self.t / "ran").exists(), r.stderr)
        self.assertEqual(results["shipped"][:2], (0, True), results["shipped"][2])
        self.assertEqual(results["unclamped"][:2], (76, False), results["unclamped"][2])
        self.assertRegex(self.admission(results["unclamped"][2])[-1], r"state=timeout reason=stale ")

    def test_an_owner_replaced_during_the_grace_is_not_reclaimed_on_that_grace(self):
        # Rule: the grace proves one owner dead. A different (also dead) owner that appears
        # while we sleep starts its own grace; reclaiming on the old one would take a slot
        # nobody proved free.
        self.env["NS_BOOT_LOCK_GRACE_S"] = "3"
        token = self.hold_token(0, pid=self.dead_pid())
        self.hold_token(1)
        self.hold_token(2)
        waiter = self.start("shared", f"touch {self.t}/ran", "--wait", "4", "--refuse-rc", "76",
                            "--status-lines")
        ready, _, _ = select.select([waiter.stderr], [], [], HANG_S)
        self.assertTrue(ready)
        self.assertIn("reason=stale", waiter.stderr.readline())
        time.sleep(1)
        replaced = f"pid={self.dead_pid()}\npurpose=another crashed Mac\nmode=shared\n"
        (token / "owner").write_text(replaced)
        try:
            self.assertEqual(waiter.wait(HANG_S), 76, waiter.stderr.read())
        except subprocess.TimeoutExpired:
            self.fail("the waiter outlived its bound")
        self.assertFalse((self.t / "ran").exists())
        self.assertEqual((token / "owner").read_text(), replaced)

    def test_one_dead_removable_token_is_reclaimed_within_the_bound(self):
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        self.hold_token(pid=self.dead_pid())
        # Bound is 30s (matching test_waiter_is_admitted_when_the_holder_releases) to accommodate
        # fork/exec and sweep latency under heavy CI host contention without prematurely timing out.
        r = self.run_shared("--wait", "30", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((self.t / "ran").exists())
        lines = self.admission(r.stderr)
        self.assertEqual(lines[0], "[BOOT-ADMISSION] state=waiting reason=stale bound_s=30 max=1")
        self.assertRegex(lines[-1], r"^\[BOOT-ADMISSION\] state=admitted ")
        self.assertLessEqual(self.field(lines[-1], "waited_s"), 30)

    def test_a_timeout_is_always_preceded_by_its_waiting_line(self):
        # --wait 0: the first pass already outlives the bound, the case that printed a bare
        # timeout on a loaded host. The app shows the wait from the waiting line.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.hold_token()
        r = self.run_shared("--wait", "0", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 76, r.stderr)
        lines = self.admission(r.stderr)
        self.assertEqual(len(lines), 2, lines)
        self.assertEqual(lines[0], "[BOOT-ADMISSION] state=waiting reason=shared-cap bound_s=0 max=1")
        self.assertRegex(lines[1], r"^\[BOOT-ADMISSION\] state=timeout reason=shared-cap ")

    def test_admitted_is_reported_only_after_the_exclusive_recheck(self):
        # An exclusive holder appears between our token mkdir and the re-check (a python3
        # shim does it right after the first token claim). We must step aside without ever
        # reporting admitted.
        holder = subprocess.Popen(["sleep", "60"])
        self.procs.append(holder)
        bindir = self.t / "bin"
        bindir.mkdir()
        real = shutil.which("python3")
        shim = bindir / "python3"
        shim.write_text(
            "#!/bin/bash\n"
            f"{shlex.quote(real)} \"$@\"; rc=$?\n"
            f'case "${{5:-}}:${{6:-}}" in claim:*/token*) if [ ! -e {shlex.quote(str(self.t / "fired"))} ]; then '
            f"touch {shlex.quote(str(self.t / 'fired'))}; mkdir -p {shlex.quote(str(self.t / 'lock'))}; "
            f"printf 'pid={holder.pid}\\nmode=exclusive\\n' > {shlex.quote(str(self.t / 'lock' / 'owner'))}; fi ;; esac\n"
            "exit $rc\n")
        shim.chmod(0o755)
        self.env["PATH"] = f"{bindir}{os.pathsep}{self.env['PATH']}"
        r = self.run_shared("--wait", "1", "--refuse-rc", "76", "--status-lines")
        self.assertTrue((self.t / "fired").exists(), "the shim never ran")
        self.assertEqual(r.returncode, 76, r.stderr)
        lines = self.admission(r.stderr)
        self.assertFalse([l for l in lines if "state=admitted" in l], lines)
        self.assertRegex(lines[-1], r"state=timeout reason=exclusive ")
        self.assertEqual(list((self.t / "shared").glob("token*")), [])

    def test_cancel_during_the_wait_exits_promptly_and_leaves_no_token(self):
        # A 30 s poll: a foreground sleep would hold the TERM trap for most of it. The 15 s
        # bound below is half that, so a loaded host cannot pass that mutant or fail the fix.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_POLL_S"] = "30"
        holder = self.hold_token()
        waiter = self.start("shared", f"touch {self.t}/ran", "--wait", "120", "--status-lines")
        ready, _, _ = select.select([waiter.stderr], [], [], HANG_S)
        self.assertTrue(ready)
        self.assertIn("state=waiting", waiter.stderr.readline())
        time.sleep(0.5)  # inside the 30 s poll sleep
        start = time.monotonic()
        waiter.terminate()
        try:
            self.assertEqual(waiter.wait(HANG_S), 130)
        except subprocess.TimeoutExpired:
            self.fail("Cancel (TERM) left the waiting launcher running")
        self.assertLess(time.monotonic() - start, 15.0, "Cancel waited for the poll sleep")
        self.assertFalse((self.t / "ran").exists())
        self.assertEqual(sorted(p.name for p in (self.t / "shared").glob("token*")), [holder.name])

    # ---- #3021: everything under the lock roots is untrusted input --------------------------------
    def victim(self, name="victim-rc", text="# victim's own file\n"):
        """A file of 'ours' outside every root, standing in for a shell start-up file."""
        path = self.t / "home" / name
        path.parent.mkdir(exist_ok=True)
        path.write_text(text)
        return path

    def dead_exclusive(self, purpose):
        lock = self.t / "lock"
        lock.mkdir()
        (lock / "owner").write_text(f"pid={self.dead_pid()}\npurpose={purpose}\nmode=exclusive\n")
        return lock

    def test_a_planted_symlink_at_the_reclaim_log_is_not_followed(self):
        rc = self.victim()
        (self.t / "reclaims").symlink_to(rc)
        self.dead_exclusive("x; touch PWNED")
        r = self.run_shared("--wait", "30")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(rc.read_text(), "# victim's own file\n")
        self.assertTrue((self.t / "reclaims").is_symlink())

    def test_a_hard_link_at_the_reclaim_log_is_not_appended_to(self):
        rc = self.victim()
        os.link(rc, self.t / "reclaims")
        self.dead_exclusive("held")
        r = self.run_shared("--wait", "30")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(rc.read_text(), "# victim's own file\n")

    def test_recorded_text_is_one_bounded_line_of_data(self):
        canary = self.t / "PWNED"
        purpose = (f"$(touch {canary}) `touch {canary}` ;touch {canary}\n"
                   "\x1b]0;title\x07injected=line\n") + "A" * (1 << 20)
        self.dead_exclusive(purpose)
        st = subprocess.run([str(TOOL), "status"], env=self.env, text=True, capture_output=True,
                            timeout=HANG_S)
        self.assertNotIn("\x1b", st.stdout)
        self.assertLess(len(st.stdout), 16384)
        r = self.run_shared("--wait", "30")
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = (self.t / "reclaims").read_text().splitlines()
        self.assertEqual(len(lines), 1, lines[:3])
        self.assertLessEqual(len(lines[0]), 1024)
        self.assertNotIn("\x1b", lines[0])
        self.assertFalse(canary.exists())
        self.assertEqual(sorted(p.name for p in self.t.iterdir() if p.name.startswith("PWN")), [])

    def test_a_symlinked_token_root_is_refused_and_its_target_untouched(self):
        target = self.t / "home" / "private-dir"
        target.mkdir(parents=True)
        target.chmod(0o700)
        (self.t / "shared").symlink_to(target)
        for extra in (("--status-lines",), ()):
            r = self.run_shared("--wait", "1", *extra)
            self.assertEqual(r.returncode, 2, r.stderr)
            self.assertIn("refusing lock root", r.stderr)
            self.assertNotIn("[BOOT-ADMISSION] state=admitted", r.stderr)
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o700)
        self.assertEqual(list(target.iterdir()), [])

    def lockfs_rule(self, path, pretend_uid, args=None):
        """Production bootstrap; only the endpoint stat UID is simulated, not ancestry/FDs.

        This exercises the foreign-owner policy branch, not actual cross-account execution.
        """
        code = re.search(r"^LOCKFS_PY='(.*?)'$", TOOL.read_text(), re.S | re.M).group(1)
        wrapper = """import os, sys
real_fstat = os.fstat
target = os.stat(sys.argv[1])
pretend_uid = int(sys.argv[2])
def endpoint_stat(fd):
    st = real_fstat(fd)
    if (st.st_dev, st.st_ino) == (target.st_dev, target.st_ino):
        values = list(st)
        values[4] = pretend_uid
        return os.stat_result(values)
    return st
os.fstat = endpoint_stat
code = sys.stdin.read()
action = sys.argv[4:] or ["__lockfs", "root", sys.argv[1]]
sys.argv = ["helper", "bootstrap", sys.argv[3], "/bin/bash", *action]
exec(code)
"""
        env = {**self.env, "NS_BOOT_SHARED_ROOT": str(path)}
        return subprocess.run([sys.executable, "-c", wrapper, str(path), str(pretend_uid), str(TOOL), *(args or ())],
                              input=code, env=env, text=True, capture_output=True,
                              timeout=HANG_S).returncode

    def test_a_root_of_another_account_must_have_the_shared_sticky_shape(self):
        root = self.t / "foreign-root"
        root.mkdir()
        root.chmod(0o755)
        self.assertEqual(self.lockfs_rule(root, os.getuid() + 4242), 2)
        root.chmod(0o1777)
        self.assertEqual(self.lockfs_rule(root, os.getuid() + 4242), 0)
        self.assertEqual(stat.S_IMODE(root.stat().st_mode), 0o1777)
        token = root / "token0"
        token.mkdir()
        (token / "owner").write_text(f"pid={os.getpid()}\n")
        self.assertEqual(self.lockfs_rule(root, os.getuid() + 4242,
                                        ("__lockfs", "snapshot", str(token))), 0)

    def test_a_fifo_owner_record_never_blocks_the_bound(self):
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        token = self.t / "shared" / "token0"
        token.mkdir(parents=True)
        os.mkfifo(token / "owner")
        for extra in (("--status-lines",), ()):
            r = self.run_shared("--wait", "2", "--refuse-rc", "76", *extra, timeout=30)
            self.assertEqual(r.returncode, 76, r.stderr)
        st = subprocess.run([str(TOOL), "status"], env=self.env, text=True, capture_output=True, timeout=30)
        self.assertEqual(st.returncode, 0)

    def test_a_fifo_dead_since_record_never_blocks_the_bound(self):
        self.env["NS_BOOT_LOCK_GRACE_S"] = "30"
        token = self.hold_token(0, pid=self.dead_pid())
        os.mkfifo(token / "dead-since")
        self.hold_token(1)
        self.hold_token(2)
        r = self.run_shared("--wait", "2", "--refuse-rc", "76", "--status-lines", timeout=30)
        self.assertEqual(r.returncode, 76, r.stderr)

    def test_a_symlinked_owner_record_is_not_read_through(self):
        text = f"pid={self.dead_pid()}\npurpose=SECRET-CONTENT\n"
        secret = self.victim("secret", text)
        token = self.t / "shared" / "token0"
        token.mkdir(parents=True)
        (token / "owner").symlink_to(secret)
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        st = subprocess.run([str(TOOL), "status"], env=self.env, text=True, capture_output=True, timeout=30)
        self.assertNotIn("SECRET-CONTENT", st.stdout)
        r = self.run_shared("--wait", "2", "--refuse-rc", "76")
        self.assertNotIn("SECRET-CONTENT", r.stderr)
        self.assertFalse((self.t / "reclaims").exists() and "SECRET" in (self.t / "reclaims").read_text())
        self.assertEqual(secret.read_text(), text)

    def test_non_numeric_recorded_fields_are_never_evaluated(self):
        # bash evaluates array subscripts in arithmetic: X[$(cmd)] runs cmd if the text reaches
        # $(( )), (( )) or [[ -lt ]] unvalidated (X must be a set array under `set -u`).
        # Short and space-free, so it survives the 64-byte dead-since read and `read` splitting.
        canary = Path(self.env["NS_BOOT_LOCK_RECLAIMS"] + ".x")
        evil = "BASH_VERSINFO[$(>$NS_BOOT_LOCK_RECLAIMS.x)]"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        token = self.hold_token(0, pid=self.dead_pid())
        (token / "dead-since").write_text(f"{evil} {evil}\n")
        other = self.t / "shared" / "token1"
        other.mkdir()
        (other / "owner").write_text(f"pid={evil}\nmode=shared\n")
        self.hold_token(2)
        r = self.run_shared("--wait", "3", "--refuse-rc", "76", "--status-lines")
        self.assertIn(r.returncode, (0, 76), r.stderr)
        st = subprocess.run([str(TOOL), "status"], env=self.env, text=True, capture_output=True, timeout=30)
        self.assertIn("UNATTRIBUTED", st.stdout)
        self.assertFalse(canary.exists(), "recorded text was evaluated as code")

    def test_the_classify_recheck_refuses_a_fresh_claim_on_the_reclaimed_slot(self):
        # #3020 review: an ownerless OLD token's id is the empty checksum, and so is a fresh claim
        # that has not published its owner yet; only the locked classify re-check (OLD vs FRESH)
        # keeps the reclaimer from removing that fresh claim.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "4"
        self.env["NS_BOOT_LOCK_UNATTRIBUTED_S"] = "60"
        token = self.t / "shared" / "token0"
        token.mkdir(parents=True)
        old = time.time() - 3600
        os.utime(token, (old, old))
        waiter = self.start("shared", f"touch {self.t}/ran", "--wait", "8", "--refuse-rc", "76",
                            "--status-lines")
        ready, _, _ = select.select([waiter.stderr], [], [], HANG_S)
        self.assertTrue(ready)
        self.assertIn("reason=stale", waiter.stderr.readline())
        time.sleep(1.5)        # inside the reclaimer's 4 s grace, after its own pre-grace judgement
        shutil.rmtree(token)
        token.mkdir()          # another starter's claim, before it publishes its owner
        try:
            self.assertEqual(waiter.wait(HANG_S), 76, waiter.stderr.read())
        except subprocess.TimeoutExpired:
            self.fail("the waiter outlived its bound")
        self.assertTrue(token.is_dir(), "a fresh claim was reclaimed as the old ownerless token")
        self.assertFalse((self.t / "ran").exists())

    def test_snapshot_does_not_join_malformed_dead_since_fields(self):
        # A checksum on another line, or followed by extra words, never shortened a grace
        # under Bash read. Batching must not silently accept either as a valid inherited age.
        source = TOOL.read_text()
        code = re.search(r"LOCKFS_PY='(.*?)'\nlockfs\(\)", source, re.S).group(1)
        token = self.hold_token(0, pid=self.dead_pid())
        checksum = "".join(subprocess.check_output(
            ["cksum"], input=(token / "owner").read_bytes(), timeout=60).decode().split())
        for record in (f"0\n{checksum}\n", f"0 {checksum} extra\n"):
            with self.subTest(record=record):
                (token / "dead-since").write_text(record)
                snapshot = subprocess.check_output(
                    [str(TOOL), "__lockfs", "snapshot", str(token)], env=self.env, text=True, timeout=120).strip()
                self.assertEqual(snapshot.split("|")[3:], ["", ""])

    def test_locked_snapshot_rejects_changed_owner_for_remove_and_mark(self):
        # A batch is one observation, not a certificate carried across the grace. Under the
        # reclaim flock a NEW snapshot must reject an owner that became live in the meantime.
        # The mutant supplies the caller snapshot at that seam; it changes a live token in
        # both actions, proving these assertions exercise the freshness contract.
        source = TOOL.read_text()
        fresh = '        fields = snapshot(d)'
        self.assertEqual(source.count(fresh), 1, "locked snapshot seam moved")
        mutant = self.t / "stale-snapshot-tool"
        mutant.write_text(source.replace(fresh, '        fields = os.environ["NS_BOOT_LOCK_TEST_STALE_SNAPSHOT"].split("|")'))
        mutant.chmod(0o755)
        code = re.search(r"LOCKFS_PY='(.*?)'\nlockfs\(\)", source, re.S).group(1)
        for tool, stale in ((TOOL, False), (mutant, True)):
            for action in ("remove-cksum", "mark-dead"):
                with self.subTest(stale=stale, action=action):
                    token = self.t / f"snapshot-{stale}-{action}"
                    token.mkdir()
                    owner = token / "owner"
                    owner.write_text(f"pid={self.dead_pid()}\npurpose=old\n")
                    snapshot = subprocess.check_output(
                        [str(TOOL), "__lockfs", "snapshot", str(token)], env=self.env, text=True, timeout=120).strip()
                    checksum = snapshot.split("|")[2]
                    self.assertTrue(checksum, "caller observation did not read its owner")
                    live = f"pid={os.getpid()}\npurpose=new live owner\n"
                    owner.write_text(live)
                    env = {**self.env, "NS_BOOT_LOCK_TEST_STALE_SNAPSHOT": snapshot}
                    r = subprocess.run([str(tool), "__locked", str(token), action,
                                        checksum, "DEAD", str(int(time.time()))],
                                       env=env, text=True, capture_output=True, timeout=HANG_S)
                    if stale:
                        self.assertEqual(r.returncode, 0, r.stderr)
                        if action == "remove-cksum":
                            self.assertFalse(token.exists(), "mutant did not expose stale removal")
                        else:
                            self.assertTrue((token / "dead-since").exists(),
                                            "mutant did not write into the changed holder")
                    else:
                        self.assertEqual(r.returncode, 1, r.stderr)
                        self.assertEqual(owner.read_text(), live)
                        self.assertFalse((token / "dead-since").exists())

    def test_synchronous_removal_ends_with_the_lock_holder(self):
        import fcntl
        import signal
        token = self.hold_token(0, pid=self.dead_pid())
        (token / "kept").write_text("private fixture")
        checksum = "".join(subprocess.check_output(["cksum"], input=(token / "owner").read_bytes(), timeout=60).decode().split())
        hook = self.t / "sync-hook"
        hook.mkdir()
        env = {**self.env, "NS_BOOT_LOCK_TEST_HOOKS": "1", "NS_BOOT_LOCK_TEST_PAUSE_DIR": str(hook)}
        proc = subprocess.Popen([str(TOOL), "__locked", str(token), "remove-cksum", checksum, "DEAD"],
                                env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.procs.append(proc)
        end = time.monotonic() + HANG_S
        while time.monotonic() < end and not list(hook.glob("paused.*")):
            time.sleep(0.02)
        paused = list(hook.glob("paused.*"))
        self.assertEqual(len(paused), 1)
        helper_pid = int(paused[0].name.split(".")[1])
        def identity():
            return subprocess.check_output(["ps", "-p", str(helper_pid), "-o", "pid=,ppid=,lstart=,command="], text=True, timeout=60)
        owned = identity()
        self.assertEqual([int(v) for v in owned.split(maxsplit=2)[:2]], [helper_pid, proc.pid])
        self.assertIn("python", owned.lower())
        fd = os.open(token, os.O_RDONLY)
        try:
            with self.assertRaises(BlockingIOError):
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assertEqual(identity(), owned)
            os.kill(helper_pid, signal.SIGKILL)  # exact positively-owned private fixture only
            self.assertNotEqual(proc.wait(HANG_S), 0)
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assertEqual((token / "kept").read_text(), "private fixture")
            self.assertFalse(list(hook.glob("go.*")))
            # No remover descendant exists: mutation is synchronous in the dead helper.
            self.assertNotIn('subprocess.call(["rm",', TOOL.read_text())
        finally:
            os.close(fd)

    def test_fused_reclaim_rechecks_path_identity_before_removal(self):
        # The helper holds the OLD inode across the hook. If the path now names another
        # claim, rm must never target it; the control removes that final identity guard.
        source = TOOL.read_text()
        anchor = """            pause_before_remove()
            if not same_directory(d, path):
                sys.exit(1)
"""
        self.assertEqual(source.count(anchor), 1, "identity control anchor moved")
        mutant = self.t / "wrong-inode-tool"
        unsafe = source.replace(anchor, "            pause_before_remove()\n")
        unsafe = unsafe.replace("            remove_directory(d, path)", "            import shutil; shutil.rmtree(path)")
        mutant.write_text(unsafe)
        mutant.chmod(0o755)
        for tool, unsafe in ((TOOL, False), (mutant, True)):
            with self.subTest(unsafe=unsafe):
                token = self.t / f"identity-{unsafe}"
                token.mkdir()
                (token / "owner").write_text(f"pid={self.dead_pid()}\npurpose=old\n")
                checksum = "".join(subprocess.check_output(
                    ["cksum"], input=(token / "owner").read_bytes(), timeout=60).decode().split())
                hook = self.t / f"identity-hook-{unsafe}"
                hook.mkdir()
                env = {**self.env, "NS_BOOT_LOCK_TEST_HOOKS": "1",
                       "NS_BOOT_LOCK_TEST_PAUSE_DIR": str(hook)}
                proc = subprocess.Popen([str(tool), "__locked", str(token), "remove-cksum",
                                         checksum, "DEAD"], env=env, text=True,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                self.procs.append(proc)
                end = time.monotonic() + HANG_S
                while time.monotonic() < end and not list(hook.glob("paused.*")):
                    time.sleep(0.02)
                paused = list(hook.glob("paused.*"))
                self.assertEqual(len(paused), 1, "the fused helper never reached its identity seam")
                helper_pid = paused[0].name.split(".")[1]
                token.rename(self.t / f"old-inode-{unsafe}")
                token.mkdir()
                live = f"pid={os.getpid()}\npurpose=new live owner\n"
                (token / "owner").write_text(live)
                (hook / f"go.{helper_pid}").touch()
                self.assertEqual(proc.wait(HANG_S), 0 if unsafe else 1, proc.stderr.read())
                if unsafe:
                    self.assertFalse(token.exists(), "control did not expose wrong-inode removal")
                else:
                    self.assertEqual((token / "owner").read_text(), live)

    def test_an_ownerless_old_token_is_reclaimed_by_the_bounded_path(self):
        # Writing dead-since into an ownerless token refreshed its directory's age, so the
        # bounded (--status-lines) path re-judged it FRESH and never reclaimed it.
        self.env["NS_BOOT_SHARED_MAX"] = "1"
        self.env["NS_BOOT_LOCK_GRACE_S"] = "1"
        self.env["NS_BOOT_LOCK_UNATTRIBUTED_S"] = "60"
        token = self.t / "shared" / "token0"
        token.mkdir(parents=True)
        old = time.time() - 3600
        os.utime(token, (old, old))
        r = self.run_shared("--wait", "8", "--refuse-rc", "76", "--status-lines")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((self.t / "ran").exists())


    def test_free_claim_uses_two_helpers_and_detects_the_split_control(self):
        # First real date +%s is STARTED. Proxies observe names without changing the clock.
        bindir = self.t / "count-bin"
        bindir.mkdir()
        log, started = self.t / "helpers.log", self.t / "started"
        real_python, real_date = shutil.which("python3"), shutil.which("date")
        (bindir / "python3").write_text("#!/bin/bash\n"
            f'if [ -e {shlex.quote(str(started))} ]; then printf "%s\\n" "${{5:-preflight}}" >> {shlex.quote(str(log))}; fi\n'
            f'exec {shlex.quote(real_python)} "$@"\n')
        (bindir / "date").write_text("#!/bin/bash\n"
            f'if [ "${{1:-}}" = +%s ]; then touch {shlex.quote(str(started))}; fi\n'
            f'exec {shlex.quote(real_date)} "$@"\n')
        for child in bindir.iterdir(): child.chmod(0o755)
        source = TOOL.read_text()
        anchor = ('    owner_body="$(owner_record shared "$3" 0)" || die "cannot format shared token owner record"\n'
                  '    receipt="$(lockfs claim "$t" "$SHARED_ROOT" <<<"$owner_body")"; claim_rc=$?')
        self.assertEqual(source.count(anchor), 1)
        split = '''    ensure_root "$SHARED_ROOT"
    if strict_mkdir "$t"; then
        write_owner "$t" shared "$3" 0 || die "split control publication failed"
        receipt="$HELD_ID 1"; claim_rc=0
    else
        receipt=""; claim_rc=17
    fi'''
        control = self.t / "split-claim-control"
        control.write_text(source.replace(anchor, split))
        control.chmod(0o755)
        dead = self.hold_token(0, pid=self.dead_pid())
        owner = (dead / "owner").read_bytes()
        for tool, expected in ((TOOL, ["claim", "validate"]),
                               (control, ["root", "mkdir", "write", "validate"])):
            with self.subTest(tool=tool.name):
                log.unlink(missing_ok=True)
                started.unlink(missing_ok=True)
                result = subprocess.run([str(tool), "shared", "--wait", "5", "--status-lines", "--", "true"],
                                        env={**self.env, "PATH": str(bindir) + os.pathsep + self.env["PATH"]},
                                        text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(result.returncode, 0, result.stderr)
                names = log.read_text().splitlines()
                self.assertIn("payload", names)
                self.assertEqual(names[:names.index("payload")], expected)
                critical = names[:names.index("payload")]
                print(f"HELPER-COUNT tool={tool.name} observed={critical}", flush=True)
                self.assertEqual((dead / "owner").read_bytes(), owner)

    def test_root_failure_is_fatal_on_free_all_held_and_exclusive_routes(self):
        source = TOOL.read_text()
        anchor = 'def root_guard(path):\n'
        self.assertEqual(source.count(anchor), 1)
        tool = self.t / "failed-root-guard"
        tool.write_text(source.replace(anchor, anchor + '    raise OSError("root fixture failure")\n'))
        tool.chmod(0o755)
        for route in ("free", "all-held", "exclusive"):
            with self.subTest(route=route):
                (self.t / "ran").unlink(missing_ok=True)
                shutil.rmtree(self.t / "shared", ignore_errors=True)
                shutil.rmtree(self.t / "lock", ignore_errors=True)
                if route == "all-held":
                    for k in range(3): self.hold_token(k)
                if route == "exclusive":
                    lock = self.t / "lock"
                    lock.mkdir()
                    holder = subprocess.Popen(["sleep", "60"])
                    self.procs.append(holder)
                    (lock / "owner").write_text(f"pid={holder.pid}\nmode=exclusive\n")
                result = subprocess.run([str(tool), "shared", "--wait", "0", "--status-lines", "--", "touch", str(self.t / "ran")],
                                        env=self.env, text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertFalse((self.t / "ran").exists())
                self.assertNotIn("state=timeout", result.stderr)
                self.assertNotIn("state=admitted", result.stderr)

    def test_malformed_or_unknown_claim_receipt_grants_no_cleanup(self):
        source = TOOL.read_text()
        anchor = '            print(identity + " 1", flush=True)'
        self.assertEqual(source.count(anchor), 1)
        for label, reply in (("malformed", '            print("not-an-inode 1", flush=True)'),
                             ("extra", '            print(identity + " 1 extra", flush=True)'),
                             ("unknown", anchor + '\n            sys.exit(42)')):
            with self.subTest(label=label):
                shutil.rmtree(self.t / "shared", ignore_errors=True)
                tool = self.t / label
                tool.write_text(source.replace(anchor, reply))
                tool.chmod(0o755)
                result = subprocess.run([str(tool), "shared", "--wait", "1", "--status-lines", "--", "touch", str(self.t / "ran")],
                                        env=self.env, text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertFalse((self.t / "ran").exists())
                self.assertNotIn("state=admitted", result.stderr)
                self.assertNotIn("left ", result.stderr, "untrusted receipt registered cleanup")
                token = self.t / "shared" / "token0"
                self.assertTrue(token.is_dir(), "untrusted receipt authorized cleanup")
                self.assertRegex((token / "owner").read_text(), r"^pid=[0-9]+\n")

    def test_failed_publication_leaves_an_unexpected_owner_untouched(self):
        source = TOOL.read_text()
        anchor = 'def write_record(d, name, data):\n'
        for mode in (0o644, 0o000):
            with self.subTest(mode=oct(mode)):
                shutil.rmtree(self.t / "shared", ignore_errors=True)
                injected = ('    if name == "owner":\n'
                            '        fd = os.open("owner", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644, dir_fd=d)\n'
                            '        os.write(fd, b"pid=1\\n")\n'
                            f'        os.fchmod(fd, {mode})\n'
                            '        os.close(fd)\n'
                            '        raise OSError("publication fixture failure with unexpected owner")\n')
                tool = self.t / f"unexpected-owner-{mode}"
                tool.write_text(source.replace(anchor, anchor + injected))
                tool.chmod(0o755)
                result = subprocess.run([str(tool), "shared", "--wait", "1", "--status-lines", "--", "touch", str(self.t / "ran")],
                                        env=self.env, text=True, capture_output=True, timeout=HANG_S)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertFalse((self.t / "ran").exists())
                self.assertNotIn("state=admitted", result.stderr)
                owner = self.t / "shared" / "token0" / "owner"
                self.assertTrue(owner.is_file(), "unexpected owner was removed")
                self.assertEqual(stat.S_IMODE(owner.stat().st_mode), mode)
                owner.chmod(0o644)  # readback only after checking the production mode stayed intact
                self.assertEqual(owner.read_text(), "pid=1\n")

    def test_cancel_at_claim_transfer_boundaries_never_admits_or_removes_a_replacement(self):
        # These copies pause actual production seams. TERM can be deferred until a foreground
        # helper returns: release that deliberate pause before asserting prompt completion.
        # This is not an atomic-transfer or suspended-helper cancellation promise.
        source = TOOL.read_text()
        seams = {
            "pre-publication": ('                write_record(d, "owner", owner_bytes)',
                                '                pause_before_remove()\n'),
            "published-before-registration": ('            print(identity + " 1", flush=True)',
                                               '            pause_before_remove()\n'),
            "registered": ('    HELD="$t"; HELD_ID="$identity"; HELD_PUBLISHED="$published"', ""),
        }
        for phase, (anchor, before) in seams.items():
            self.assertEqual(source.count(anchor), 1)
            for replacement in (False, True):
                with self.subTest(phase=phase, replacement=replacement):
                    case = self.t / f"cancel-{phase}-{replacement}"
                    hook = case / "hook"
                    hook.mkdir(parents=True)
                    tool = case / "tool"
                    if phase == "registered":
                        # The 30 s pause is ours: cancel only after nap publishes the PID
                        # its TERM trap can stop. Otherwise an orphan sleep can retain
                        # stderr for 30 s after status 130; this is not a spawn/publication
                        # atomicity test or a change to the production nap contract.
                        nap_anchor = 'nap() { sleep "$1" & NAP_PID=$!;'
                        self.assertEqual(source.count(nap_anchor), 1)
                        changed = source.replace(anchor, anchor + '\n    nap 30')
                        changed = changed.replace(
                            nap_anchor, nap_anchor + ' [[ "$1" != 30 ]] || : > "$NS_BOOT_LOCK_TEST_PAUSE_DIR/registered";')
                    else:
                        changed = source.replace(anchor, before + anchor)
                    tool.write_text(changed)
                    tool.chmod(0o755)
                    shared = case / "shared"
                    env = {**self.env, "NS_BOOT_SHARED_ROOT": str(shared), "NS_BOOT_SHARED_MAX": "1",
                           "NS_BOOT_LOCK_TEST_HOOKS": "1", "NS_BOOT_LOCK_TEST_PAUSE_DIR": str(hook)}
                    proc = subprocess.Popen([str(tool), "shared", "--wait", "5", "--status-lines", "--", "touch", str(case / "ran")],
                                            env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                    self.procs.append(proc)
                    end = time.monotonic() + HANG_S
                    while time.monotonic() < end and not list(hook.iterdir()): time.sleep(0.02)
                    markers = list(hook.iterdir())
                    self.assertEqual(len(markers), 1, "actual claim boundary was not reached")
                    token = shared / "token0"
                    if replacement:
                        token.rename(case / "original-claim")
                        token.mkdir()
                        (token / "owner").write_text(f"pid={os.getpid()}\n")
                    begin = time.monotonic()
                    proc.terminate()
                    if phase != "registered":
                        (hook / ("go." + markers[0].name.split(".")[1])).touch()
                    status = proc.wait(HANG_S)
                    stderr = proc.stderr.read()
                    self.assertEqual(status, 130, stderr)
                    self.assertLess(time.monotonic() - begin, 15)
                    self.assertNotIn("state=admitted", stderr)
                    self.assertFalse((case / "ran").exists())
                    residue = token.exists()
                    if replacement:
                        self.assertEqual((token / "owner").read_text(), f"pid={os.getpid()}\n")
                    elif residue:
                        self.assertEqual(stat.S_IMODE(token.stat().st_mode) & 0o022, 0)
                        self.assertTrue((token / "owner").read_text().startswith(f"pid={proc.pid}\n"))
                        retry_env = {**env, "NS_BOOT_LOCK_TEST_HOOKS": "", "NS_BOOT_LOCK_TEST_PAUSE_DIR": ""}
                        retry = subprocess.run([str(TOOL), "shared", "--wait", "5", "--", "true"],
                                               env=retry_env, text=True, capture_output=True, timeout=HANG_S)
                        self.assertEqual(retry.returncode, 0, retry.stderr)
                    if phase == "registered" and not replacement:
                        self.assertFalse(token.exists(), "registered exact claim was not cleaned")
                    print(f"CANCEL-TRANSFER phase={phase} replacement={replacement} residue_before_recovery={residue} status={status}", flush=True)

    def test_root_replacement_refuses_admission_from_the_old_binding(self):
        source = TOOL.read_text()
        anchor = 'def root_current(entry):\n'
        self.assertEqual(source.count(anchor), 1)
        mutant = self.t / "ignore-root-identity"
        mutant.write_text(source.replace(anchor, anchor + '    return True  # identity mutant\n'))
        mutant.chmod(0o755)
        for tool, bypass in ((TOOL, False), (mutant, True)):
            with self.subTest(bypass=bypass):
                case = self.t / f"root-binding-{bypass}"
                case.mkdir()
                shared = case / "shared"
                token = shared / "token0"
                token.mkdir(parents=True)
                (token / "owner").write_text(f"pid={self.dead_pid()}\npurpose=fixture\n")
                hook = case / "hook"
                hook.mkdir()
                env = {**self.env, "NS_BOOT_SHARED_ROOT": str(shared), "NS_BOOT_SHARED_MAX": "1",
                       "NS_BOOT_LOCK_TEST_HOOKS": "1", "NS_BOOT_LOCK_TEST_PAUSE_DIR": str(hook)}
                proc = subprocess.Popen([str(tool), "shared", "--wait", "5", "--status-lines", "--",
                                         "touch", str(case / "ran")], env=env, text=True,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                self.procs.append(proc)
                end = time.monotonic() + HANG_S
                while time.monotonic() < end and not list(hook.glob("paused.*")):
                    time.sleep(0.02)
                paused = list(hook.glob("paused.*"))
                self.assertEqual(len(paused), 1)
                shared.rename(case / "original-root")
                shared.mkdir(mode=0o1777)
                (hook / ("go." + paused[0].name.split(".")[1])).touch()
                rc = proc.wait(HANG_S)
                self.assertEqual(rc, 0 if bypass else 2, proc.stderr.read())
                self.assertEqual((case / "ran").exists(), bypass)
                self.assertEqual(list(shared.iterdir()), [], "replacement root was mutated")

    def test_release_uses_the_retained_original_root_and_exact_claim(self):
        shared = self.t / "shared"
        old = self.t / "old-root"
        # Benign private namespace replacement after admission. Cleanup must retire the
        # original claim through its FD and leave the replacement directory contents alone.
        body = (f'mv {shared} {old}; mkdir {shared}; mkdir {shared}/token0; '
                f'printf unchanged > {shared}/token0/marker')
        proc = self.start("shared", body, "--wait", "5")
        self.assertEqual(proc.wait(HANG_S), 0, proc.stderr.read())
        self.assertFalse((old / "token0").exists())
        self.assertEqual((shared / "token0" / "marker").read_text(), "unchanged")

    def test_root_validation_generic_failure_is_not_swallowed(self):
        source = TOOL.read_text()
        anchor = 'def root_guard(path):\n'
        mutant = self.t / "root-validator-unavailable"
        mutant.write_text(source.replace(anchor, anchor + '    raise OSError("root fixture failure")\n'))
        mutant.chmod(0o755)
        for k in range(3):
            self.hold_token(k)
        result = subprocess.run([str(mutant), "shared", "--wait", "1", "--", "touch", str(self.t / "ran")],
                                env=self.env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertFalse((self.t / "ran").exists())
        self.assertIn("validation failed", result.stderr)

    def test_payload_keeps_caller_fds_but_not_private_root_bindings(self):
        read_fd, write_fd = os.pipe()
        self.addCleanup(os.close, read_fd)
        self.addCleanup(os.close, write_fd)
        body = "import os,sys; assert '_NS_BOOT_ROOT_BINDINGS' not in os.environ; os.write(int(sys.argv[1]), b'caller-fd')"
        result = subprocess.run([str(TOOL), "shared", "--wait", "5", "--", sys.executable, "-c", body, str(write_fd)],
                                env=self.env, pass_fds=(write_fd,), text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(os.read(read_fd, 9), b"caller-fd")

    def test_help_usage_and_status_do_not_create_roots(self):
        for args in (("--help",), (), ("shared", "--unknown"), ("status",)):
            with self.subTest(args=args):
                result = subprocess.run([str(TOOL), *args], env=self.env, text=True,
                                        capture_output=True, timeout=HANG_S)
                self.assertEqual(result.returncode, 0 if args == ("status",) else 2)
                self.assertEqual(list(self.t.iterdir()), [])

        absent = self.t / "missing-parent"
        env = {**self.env, "NS_BOOT_LOCK_ROOT": str(absent / "lock"),
               "NS_BOOT_SHARED_ROOT": str(absent / "shared"), "NS_HOST_EXCLUSIVE_ROOT": str(absent / "hostx"),
               "NS_BOOT_LOCK_RECLAIMS": str(absent / "reclaims")}
        result = subprocess.run([str(TOOL), "status"], env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("ABSENT", result.stdout)
        self.assertFalse(absent.exists())

    def test_replaced_claim_is_refused_before_the_admitted_receipt(self):
        bindir = self.t / "claim-proxy"
        bindir.mkdir()
        real_python = shutil.which("python3")
        proxy = bindir / "python3"
        # Declared interleaving: after the actual owner-publication helper succeeds,
        # replace only this private fixture token. No user or shared host path is involved.
        proxy.write_text("#!/bin/bash\n"
                         f"{shlex.quote(real_python)} \"$@\"; rc=$?\n"
                         'if [ "$rc" = 0 ] && [ "${5:-}" = claim ]; then\n'
                         f'mv "$6" {shlex.quote(str(self.t / "original-claim"))}; mkdir "$6"; '
                         'printf "pid=1\\n" > "$6/owner"\nfi\nexit "$rc"\n')
        proxy.chmod(0o755)
        env = {**self.env, "PATH": str(bindir) + os.pathsep + self.env["PATH"]}
        result = subprocess.run([str(TOOL), "shared", "--wait", "2", "--status-lines", "--", "touch", str(self.t / "ran")],
                                env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertFalse((self.t / "ran").exists())
        self.assertNotIn("state=admitted", result.stderr)
        self.assertTrue((self.t / "original-claim" / "owner").exists())
        self.assertEqual((self.t / "shared" / "token0" / "owner").read_text(), "pid=1\n")

    def test_inherited_admission_checks_root_namespace_before_its_receipt(self):
        source = TOOL.read_text()
        anchor = '    os.execv(shell, [shell, script] + args)'
        self.assertEqual(source.count(anchor), 1)
        old = self.t / "inherited-original-root"
        # Source-level interleaving fixture at the actual bootstrap exec seam; the
        # subsequent Bash/helper decision is production code, not a reimplementation.
        inserted = (f'    os.rename(os.environ["NS_BOOT_SHARED_ROOT"], {str(old)!r})\n'
                    '    os.mkdir(os.environ["NS_BOOT_SHARED_ROOT"])\n')
        # Python code lives in a single-quoted Bash value, so use JSON-compatible quotes.
        inserted = inserted.replace(repr(str(old)), '"' + str(old) + '"')
        tool = self.t / "replace-before-inherited-entry"
        tool.write_text(source.replace(anchor, inserted + anchor))
        tool.chmod(0o755)
        result = subprocess.run([str(tool), "shared", "--status-lines", "--", "touch", str(self.t / "ran")],
                                env={**self.env, "NS_BOOT_ADMITTED": "shared"}, text=True,
                                capture_output=True, timeout=HANG_S)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertNotIn("state=admitted", result.stderr)
        self.assertFalse((self.t / "ran").exists())
        self.assertTrue(old.is_dir(), "interleaving did not execute")
        self.assertEqual(list((self.t / "shared").iterdir()), [])

    def test_invalid_inherited_binding_never_falls_back_to_a_path(self):
        import json
        env = {**self.env, "_NS_BOOT_ROOT_BINDINGS": json.dumps({self.env["NS_BOOT_SHARED_ROOT"]:
               {"fd": -1, "id": [0, 0]}})}
        result = subprocess.run([str(TOOL), "shared", "--wait", "1", "--", "touch", str(self.t / "ran")],
                                env=env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertFalse((self.t / "ran").exists())
        self.assertFalse((self.t / "shared").exists())

    def test_recursive_cleanup_does_not_follow_child_links(self):
        token = self.hold_token(0, pid=self.dead_pid())
        child = token / "child"
        child.mkdir()
        (child / "entry").write_text("private fixture")
        untouched = self.t / "untouched"
        untouched.mkdir()
        (untouched / "marker").write_text("unchanged")
        (child / "link").symlink_to(untouched, target_is_directory=True)
        checksum = "".join(subprocess.check_output(["cksum"], input=(token / "owner").read_bytes(), timeout=60).decode().split())
        result = subprocess.run([str(TOOL), "__locked", str(token), "remove-cksum", checksum, "DEAD"],
                                env=self.env, text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(token.exists())
        self.assertEqual((untouched / "marker").read_text(), "unchanged")

    def test_the_slot_root_must_be_ours_and_closed(self):
        def rule(path):
            return subprocess.run([str(TOOL), "__slots", str(path)], env=self.env,
                                  text=True, capture_output=True, timeout=30).returncode
        target = self.t / "home" / "dir"
        target.mkdir(parents=True)
        target.chmod(0o700)
        link = self.t / "slots-link"
        link.symlink_to(target)
        self.assertEqual(rule(link), 2)
        self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o700)
        mine = self.t / "slots"
        mine.mkdir()
        mine.chmod(0o777)
        (mine / "existing-lease").write_text("leave unchanged")
        self.assertEqual(rule(mine), 2)
        self.assertEqual(stat.S_IMODE(mine.stat().st_mode), 0o777)
        self.assertEqual((mine / "existing-lease").read_text(), "leave unchanged")
        mine.chmod(0o700)
        self.assertEqual(rule(mine), 0)
        self.assertEqual((mine / "existing-lease").read_text(), "leave unchanged")
        fresh = self.t / "new-slots"
        self.assertEqual(rule(fresh), 0)
        self.assertFalse(fresh.stat().st_mode & 0o022)

    def test_shared_contention_race_emits_no_broken_pipe_and_preserves_owner_bytes(self):
        # Regression for CI run 47534780426: slowing date/owner_record while all shared slots
        # are live must still lose cleanly with rc=17 and never emit printf Broken pipe on stderr.
        self.env["NS_BOOT_ADMITTED"] = ""
        holders = []
        try:
            for i in range(3):
                holder = self.start("shared", f"touch {self.t}/held-{i}; read -r _", stdin=subprocess.PIPE)
                holders.append(holder)
                self.assertTrue(self.wait_for(self.t / f"held-{i}"), f"shared holder {i} never ran")
                self.assertIsNone(holder.poll(), f"shared holder {i} exited early")
            self.assertTrue((self.t / "shared" / "token0" / "owner").read_text().startswith(f"pid={holders[0].pid}\n"))

            bindir = self.t / "slow-date-bin"
            bindir.mkdir()
            real_date = shutil.which("date")
            date_proxy = bindir / "date"
            date_proxy.write_text("#!/bin/sh\nsleep 0.2\n" f"exec {shlex.quote(real_date)} \"$@\"\n")
            date_proxy.chmod(0o755)

            contender = subprocess.Popen(
                [str(TOOL), "shared", "--purpose", "pipe 'race' check", "--wait", str(ADMIT_S), "--",
                 "bash", "-c", f"cp {shlex.quote(str(self.t / 'shared' / 'token0' / 'owner'))} {shlex.quote(str(self.t / 'claimed-owner'))} && touch {shlex.quote(str(self.t / 'ran'))}"],
                env={**self.env, "PATH": str(bindir) + os.pathsep + self.env["PATH"]},
                text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            self.procs.append(contender)

            ready, _, _ = select.select([contender.stderr], [], [], HANG_S)
            self.assertTrue(ready, "contender never wrote to stderr")
            first_line = contender.stderr.readline()
            self.assertIn("waiting for a shared boot token", first_line)
            self.assertNotIn("Broken pipe", first_line)
            self.assertNotIn("write error", first_line)

            holders[0].stdin.write("\n")
            holders[0].stdin.close()
            self.assertEqual(holders[0].wait(timeout=HANG_S), 0)

            rc = contender.wait(timeout=ADMIT_S + HANG_S)
            rest_stderr = contender.stderr.read()
            self.assertEqual(rc, 0, first_line + rest_stderr)
            self.assertNotIn("Broken pipe", rest_stderr)
            self.assertNotIn("write error", rest_stderr)
            self.assertTrue((self.t / "ran").exists())
            self.assertRegex(
                (self.t / "claimed-owner").read_bytes(),
                rb"\Apid=" + str(contender.pid).encode("ascii")
                + rb"\nstarted=[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z"
                + rb"\npurpose=pipe 'race' check\nmode=shared\n\Z",
            )
        finally:
            for holder in holders:
                if not holder.stdin.closed:
                    holder.stdin.close()
                try:
                    holder.wait(timeout=HANG_S)
                except subprocess.TimeoutExpired:
                    holder.kill()
                    holder.wait(timeout=HANG_S)

    def test_piped_lockfs_claim_drains_stdin_on_eexist_and_write_owner_preserves_bytes(self):
        self.hold_token(0)
        pipe_cmd = (
            "trap '' PIPE; "
            "{ sleep 0.2; printf 'pid=1\\nstarted=2026-01-01T00:00:00Z\\npurpose=piped\\nmode=shared\\n'; } "
            f"| {shlex.quote(str(TOOL))} __lockfs claim "
            f"{shlex.quote(str(self.t / 'shared' / 'token0'))} "
            f"{shlex.quote(str(self.t / 'shared'))}; "
            'printf "statuses=%s,%s\\n" "${PIPESTATUS[0]}" "${PIPESTATUS[1]}"'
        )
        r = subprocess.run(["bash", "-c", pipe_cmd], env={**self.env, "NS_BOOT_ADMITTED": ""},
                           text=True, capture_output=True, timeout=HANG_S)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "statuses=0,17\n", r.stderr)
        self.assertNotIn("Broken pipe", r.stderr)
        self.assertNotIn("write error", r.stderr)
        shutil.rmtree(self.t / "shared")

        for extra, tail in (([], b""), (["--measurement"], b"measurement=1\n")):
            with self.subTest(measurement=bool(extra)):
                owner_copy = self.t / f"excl-owner-{int(bool(extra))}"
                p = subprocess.Popen(
                    [str(TOOL), "exclusive", "--purpose", "write 'owner' bytes", "--wait", str(ADMIT_S),
                     *extra, "--", "cp", str(self.t / "lock" / "owner"), str(owner_copy)],
                    env={**self.env, "NS_BOOT_ADMITTED": ""},
                    text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                self.procs.append(p)
                _, err = p.communicate(timeout=ADMIT_S + HANG_S)
                self.assertEqual(p.returncode, 0, err)
                self.assertRegex(
                    owner_copy.read_bytes(),
                    rb"\Apid=" + str(p.pid).encode("ascii")
                    + rb"\nstarted=[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z"
                    + rb"\npurpose=write 'owner' bytes\nmode=exclusive\n" + tail + rb"\Z",
                )


if __name__ == "__main__":
    unittest.main()
