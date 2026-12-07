import os
import importlib.util
from pathlib import Path
import signal
import subprocess
import sys
import contextlib
import tempfile
import time
import unittest
from unittest import mock

SCRIPT = Path(__file__).with_name("golden_path_gate.py")
SPEC = importlib.util.spec_from_file_location("golden_path_gate", SCRIPT)
GATE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GATE)


# Every variable that moves a lock root the gate, ns-boot-lock.sh or ss-host-lease can touch.
# Their defaults are the HOST's real roots (/tmp/ns-boot-lock, /tmp/ns-boot-shared,
# /tmp/ss-host-exclusive, /tmp/ns-boot-lock.reclaims), shared with every other agent's boots.
# Bound on waiting for the signal tests' child to write its ready file. It is a hang bound,
# not a measurement: the loop exits the moment the file exists, so a healthy run never waits
# it out. The path to that file is gate -> ss-host-lease (python) -> child (python), and on a
# host at load5 ~90 that start-up alone has taken more than the old 5 s with private lock
# roots (1 of 10 runs, #2953), which is a non-measurement, not a gate failure.
READY_DEADLINE_S = 30
# Same idea for the wait on the wrapper's exit after the signal: a hang bound only.
POST_READY_BOUND_S = 30
LOCK_ROOT_VARS = ("NS_BOOT_LOCK_ROOT", "NS_BOOT_SHARED_ROOT", "NS_HOST_EXCLUSIVE_ROOT",
                  "NS_BOOT_LOCK_RECLAIMS")


def roots_outside(env: dict, allowed: list, argv=()) -> list:
    """Lock roots in `env` (and any --lock-root in `argv`) that are unset or not inside one of
    the `allowed` real paths. Unset counts as outside: the script would then fall back to its
    /tmp default, which is the host's real root."""
    bad = []
    found = [(name, env.get(name)) for name in LOCK_ROOT_VARS]
    argv = list(argv)
    if "--lock-root" in argv:
        found.append(("--lock-root", argv[argv.index("--lock-root") + 1]))
    for name, value in found:
        if not value:
            bad.append((name, value))
            continue
        real = os.path.realpath(value)
        if not any(real == root or real.startswith(root + os.sep) for root in allowed):
            bad.append((name, value))
    return bad


class GoldenPathGateTests(unittest.TestCase):
    """Nothing here may touch the host's real lock roots (#2953).

    WHY (technical): the gate's child is ss-host-lease, whose `exclusive` mode drains live
    shared boot tokens under $NS_BOOT_SHARED_ROOT (default /tmp/ns-boot-shared) and polls every
    NS_BOOT_LOCK_POLL_S (default 5 s) before it spawns the command. A test that inherits the
    defaults therefore waits behind any other agent's live boot, and its ready deadline expires
    ("child did not start") although nothing in the gate is wrong. Plain terms: a test of the
    gate must not queue behind someone else's boot, and must not take the real lock either.

    setUp points every root at a private directory for the whole test (in-process `main()`
    reads os.environ) and audits every subprocess spawned through the `subprocess` module; a
    spawn whose environment or --lock-root resolves outside a directory this test created
    fails the test in tearDown. This proves only that the roots are private; it does not
    prove the host has no other holder of unrelated resources.
    """

    def setUp(self):
        self._private = []
        self._violations = []
        base = self.enter_private()
        patcher = mock.patch.dict(os.environ, {
            "NS_BOOT_LOCK_ROOT": str(base / "boot-lock"),
            "NS_BOOT_SHARED_ROOT": str(base / "shared"),
            "NS_HOST_EXCLUSIVE_ROOT": str(base / "hostx"),
            "NS_BOOT_LOCK_RECLAIMS": str(base / "reclaims"),
            "NS_BOOT_LOCK_POLL_S": "1"})
        patcher.start()
        self.addCleanup(patcher.stop)
        real_popen = subprocess.Popen

        def audited_popen(argv, *args, **kwargs):
            env = kwargs.get("env")
            self._violations += roots_outside(os.environ if env is None else env,
                                              self._private, argv)
            return real_popen(argv, *args, **kwargs)

        popen_patcher = mock.patch.object(subprocess, "Popen", audited_popen)
        popen_patcher.start()
        self.addCleanup(popen_patcher.stop)

    def tearDown(self):
        self.assertEqual(self._violations, [], "a spawn resolved a lock root outside the test's "
                         "private directory (it would use the host's real lock)")
        self.assertEqual(roots_outside(os.environ, self._private), [])

    def enter_private(self) -> Path:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self._private.append(os.path.realpath(directory.name))
        return Path(directory.name)

    @contextlib.contextmanager
    def private_dir(self):
        with tempfile.TemporaryDirectory() as temp:
            self._private.append(os.path.realpath(temp))
            yield temp

    def env(self, lock: Path, **extra) -> dict:
        # Private boot-pool roots: the gate must never touch the host's real locks.
        root = lock.parent
        return {**os.environ, "NS_BOOT_SHARED_ROOT": str(root / "shared"),
                "NS_HOST_EXCLUSIVE_ROOT": str(root / "hostx"), "NS_BOOT_LOCK_POLL_S": "1",
                "NS_BOOT_LOCK_RECLAIMS": str(root / "reclaims"), **extra}

    def run_gate(self, lock: Path, *command: str, timeout=60, **extra) -> subprocess.CompletedProcess:
        return subprocess.run([sys.executable, str(SCRIPT), "--lock-root", str(lock), "--",
                               *command], text=True, capture_output=True, timeout=timeout,
                              env=self.env(lock, **extra))

    def test_holds_and_releases_boot_lock_around_command(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            marker = Path(temp) / "observed-owner"
            child = self.run_gate(lock, sys.executable, "-c",
                                  "from pathlib import Path; import sys, time; "
                                  "Path(sys.argv[1]).write_text(Path(sys.argv[2]).read_text()); "
                                  "time.sleep(.1)", str(marker), str(lock / "owner"))
            self.assertEqual(child.returncode, 0, child.stderr)
            owner = marker.read_text()
            pid = int(next(line.split("=", 1)[1] for line in owner.splitlines()
                           if line.startswith("pid=")))
            self.assertNotEqual(pid, os.getpid())
            self.assertIn("started=", owner)
            self.assertIn("purpose=", owner)
            self.assertIn("expires", owner)
            self.assertIn("mode=exclusive", owner)
            self.assertFalse(lock.exists())

    def test_existing_lock_is_unmeasured_and_left_untouched(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            lock.mkdir()
            owner = lock / "owner"
            # A LIVE, unrelated holder: refused at once, never queued (decision 4). Not this
            # test process: an ancestor holder is a parent admission and passes through.
            other = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
            self.addCleanup(lambda: (other.kill(), other.wait(timeout=30)))
            text = f"pid={other.pid}\npurpose=some other live boot\nmode=exclusive\n"
            owner.write_text(text)
            start = time.monotonic()
            # A queue would wait NS_HOST_WAIT (set to 600 s here); refusal returns at once.
            result = self.run_gate(lock, sys.executable, "-c", "raise SystemExit(99)",
                                   NS_HOST_WAIT="600")
            self.assertEqual(result.returncode, 75, result.stderr)
            self.assertLess(time.monotonic() - start, 300)  # vs NS_HOST_WAIT=600
            self.assertIn("UNMEASURED", result.stderr)
            self.assertEqual(owner.read_text(), text)

    def test_running_shared_boots_drain_before_the_journey(self):
        # Decision 1 (Ken, 2026-11-08): exclusive waits for shared boots to finish.
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            shared = Path(temp) / "shared" / "token0"
            shared.mkdir(parents=True)
            # The holder releases its own token when done, as ns-boot-lock does.
            holder = subprocess.Popen([sys.executable, "-c",
                                       "import shutil,sys,time; time.sleep(3); shutil.rmtree(sys.argv[1])",
                                       str(shared)])
            try:
                (shared / "owner").write_text(f"pid={holder.pid}\nmode=shared\n")
                stamp = Path(temp) / "ran"
                result = self.run_gate(lock, sys.executable, "-c",
                                       "import pathlib,sys; pathlib.Path(sys.argv[1]).write_text('x')",
                                       str(stamp), timeout=30)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIsNotNone(holder.poll(), "the journey ran beside a live shared boot")
                self.assertTrue(stamp.exists())
            finally:
                holder.kill(); holder.wait(timeout=30)

    def test_child_status_is_preserved_and_lock_released(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            result = self.run_gate(lock, sys.executable, "-c", "raise SystemExit(7)")
            self.assertEqual(result.returncode, 7)
            self.assertFalse(lock.exists())

    def test_signal_during_popen_is_deferred_then_forwarded(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            fake = mock.Mock(pid=456789, poll=mock.Mock(return_value=0), wait=mock.Mock())
            fake_popen = mock.Mock(side_effect=lambda *_args, **_kwargs: (
                os.kill(os.getpid(), GATE.signal.SIGTERM), fake)[1])
            previous = (signal.getsignal(signal.SIGTERM), signal.getsignal(signal.SIGINT))
            try:
                with mock.patch.object(sys, "argv", [str(SCRIPT), "--lock-root", str(lock),
                                                       "--", "unused"]), \
                        mock.patch.object(GATE.subprocess, "Popen", fake_popen), \
                        mock.patch.object(GATE.os, "killpg") as killpg:
                    result = GATE.main()
            finally:
                signal.signal(signal.SIGTERM, previous[0])
                signal.signal(signal.SIGINT, previous[1])
            self.assertEqual(result, 128 + GATE.signal.SIGTERM)
            killpg.assert_called_once_with(fake.pid, GATE.signal.SIGTERM)
            fake.wait.assert_called_once_with(timeout=0.25)
            self.assertFalse(lock.exists())

    def test_orphaned_lock_of_a_killed_wrapper_is_released(self):
        # If escalation SIGKILLs the ns-host-lease wrapper, its own release never runs;
        # the gate removes the lock only when the owner record names that wrapper.
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            lock.mkdir()
            (lock / "owner").write_text("pid=424242\nmode=exclusive\n")
            GATE.release_if_orphaned(lock, 424242)
            self.assertFalse(lock.exists())
            lock.mkdir()
            (lock / "owner").write_text("pid=1\nmode=exclusive\n")
            GATE.release_if_orphaned(lock, 424242)
            self.assertTrue(lock.exists())

    def test_signal_before_spawn_never_starts_the_journey(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            real_signal = GATE.signal.signal
            fired = []

            def install_then_signal(signum, handler):
                previous = real_signal(signum, handler)
                # Once, right after the gate installs its handlers and before Popen.
                if signum == GATE.signal.SIGINT and not fired:
                    fired.append(True)
                    os.kill(os.getpid(), GATE.signal.SIGTERM)
                return previous

            previous = (signal.getsignal(signal.SIGTERM), signal.getsignal(signal.SIGINT))
            try:
                with mock.patch.object(sys, "argv", [str(SCRIPT), "--lock-root", str(lock),
                                                       "--", "unused"]), \
                        mock.patch.object(GATE.signal, "signal", new=install_then_signal), \
                        mock.patch.object(GATE.subprocess, "Popen") as popen:
                    result = GATE.main()
            finally:
                signal.signal(signal.SIGTERM, previous[0])
                signal.signal(signal.SIGINT, previous[1])
            self.assertEqual(result, 128 + GATE.signal.SIGTERM)
            popen.assert_not_called()
            self.assertFalse(lock.exists())

    def test_signal_after_spawn_stops_child_before_releasing_lock(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            ready = Path(temp) / "child-ready"
            wrapper = subprocess.Popen(
                [sys.executable, str(SCRIPT), "--lock-root", str(lock), "--",
                 sys.executable, "-c",
                 "import pathlib,sys,time; pathlib.Path(sys.argv[1]).write_text('ready'); time.sleep(30)",
                 str(ready)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                env=self.env(lock))
            try:
                deadline = time.monotonic() + READY_DEADLINE_S
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.01)
                self.assertTrue(ready.exists(), "child did not start")
                wrapper.send_signal(GATE.signal.SIGTERM)
                _stdout, stderr = wrapper.communicate(timeout=POST_READY_BOUND_S)
                self.assertEqual(wrapper.returncode, 128 + GATE.signal.SIGTERM, stderr)
                self.assertFalse(lock.exists())
            finally:
                if wrapper.poll() is None:
                    wrapper.kill()
                    wrapper.wait(timeout=30)

    def test_signal_escalates_when_child_ignores_sigterm(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-lock"
            ready = Path(temp) / "child-ready"
            wrapper = subprocess.Popen(
                [sys.executable, str(SCRIPT), "--lock-root", str(lock), "--",
                 sys.executable, "-c",
                 "import pathlib,signal,sys,time; signal.signal(signal.SIGTERM,signal.SIG_IGN); "
                 "pathlib.Path(sys.argv[1]).write_text('ready'); time.sleep(30)", str(ready)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                env=self.env(lock))
            try:
                deadline = time.monotonic() + READY_DEADLINE_S
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.01)
                self.assertTrue(ready.exists(), "child did not start")
                wrapper.send_signal(GATE.signal.SIGTERM)
                _stdout, stderr = wrapper.communicate(timeout=POST_READY_BOUND_S)
                self.assertEqual(wrapper.returncode, 128 + GATE.signal.SIGTERM, stderr)
                self.assertFalse(lock.exists())
            finally:
                if wrapper.poll() is None:
                    wrapper.kill()
                    wrapper.wait(timeout=30)

    def test_audit_is_wired_into_subprocess_spawns(self):
        # Pins the wiring, not just the predicate: a real spawn through the patched
        # subprocess.Popen with a root outside the private dirs must be recorded.
        bad = {**os.environ, "NS_BOOT_SHARED_ROOT": "/tmp/ns-boot-shared"}
        subprocess.run([sys.executable, "-c", "pass"], env=bad, check=True, timeout=120)
        self.assertEqual([name for name, _ in self._violations], ["NS_BOOT_SHARED_ROOT"])
        self._violations.clear()  # expected here; tearDown must not fail this test

    def test_guard_flags_a_root_outside_the_private_directory(self):
        # Pins the audit itself: each of these must be reported, or the guard above is blind.
        private = [os.path.realpath(self._private[0])]
        good = {name: str(Path(private[0]) / name) for name in LOCK_ROOT_VARS}
        self.assertEqual(roots_outside(good, private), [])
        for name in LOCK_ROOT_VARS:
            self.assertEqual([n for n, _ in roots_outside({**good, name: "/tmp/ns-boot-shared"},
                                                          private)], [name])
            unset = {k: v for k, v in good.items() if k != name}
            self.assertEqual([n for n, _ in roots_outside(unset, private)], [name])
        self.assertEqual([n for n, _ in roots_outside(good, private,
                         ["gate", "--lock-root", "/tmp/ns-boot-lock"])], ["--lock-root"])
        # A sibling directory sharing the prefix is not "inside".
        self.assertEqual(len(roots_outside({**good, "NS_BOOT_SHARED_ROOT": private[0] + "-x"},
                                           private)), 1)


    # Modules that mention ss-slot-boot.sh / golden_path_gate / ns-boot-lock but never start the
    # wrapper's host-lease wait: they only read its source, run --print-resolved or
    # --require-arming (both exit before the wait), or isolate through their own roots
    # (test_ns_load_ab, test_ns_measurement_lease). Adding a module here is a claim that it
    # cannot queue behind another agent's boot; say why in the commit.
    # test_siliconsheep_bundle_resources only parses the launcher's source text (it names
    # ss-slot-boot.sh as a file to scan) and never executes the wrapper.
    EXEMPT_FROM_LEASE_ROOT = {
        "test_arming_receipts", "test_ddmin", "test_ns_load_ab", "test_ns_measurement_lease",
        "test_qemu_ladder922", "test_rage128ps_census_guest_exit", "test_sheep_baseline",
        "test_sheep_lifecycle", "test_sheep_profiles", "test_sheep_runs",
        "test_siliconsheep_bundle_resources",
        "test_ss_screen_verdict", "test_ss_visual_capture_region", "test_vmon_census",
        "test_window_title"}

    def test_modules_that_start_the_slot_wrapper_isolate_the_host_lease_root(self):
        # LIMIT, stated plainly: this is a file-level text check. It proves a module that
        # starts the wrapper mentions NS_HOST_EXCLUSIVE_ROOT somewhere (a comment would
        # satisfy it, and so would setting it at one call site of several). It does not
        # prove every spawn in the module sets it; reviewers must keep that true by hand.
        # ss-slot-boot.sh waits for $NS_HOST_EXCLUSIVE_ROOT/lock (default
        # /tmp/ss-host-exclusive) on every real launch, so a test that omits the override
        # queues behind another agent's --exclusive boot for up to 30 minutes (#1675, #2953).
        offenders = []
        for path in sorted(SCRIPT.parent.glob("test_*.py")):
            text = path.read_text(encoding="utf-8")
            starts_wrapper = any(token in text for token in
                                 ("ss-slot-boot.sh", "SLOT_BOOT", "golden_path_gate.py"))
            if (starts_wrapper and "NS_HOST_EXCLUSIVE_ROOT" not in text
                    and path.stem not in self.EXEMPT_FROM_LEASE_ROOT):
                offenders.append(path.name)
        self.assertEqual(offenders, [])


if __name__ == "__main__":
    unittest.main()
