"""Tests for golden_path_gate.py under unified flock shared boot admission (#39)."""
from __future__ import annotations

import contextlib
import importlib.util
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

SCRIPT = Path(__file__).resolve().parents[1] / "core" / "golden_path_gate.py"
SPEC = importlib.util.spec_from_file_location("golden_path_gate", SCRIPT)
GATE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GATE)

READY_DEADLINE_S = 30
POST_READY_BOUND_S = 30
LOCK_ROOT_VARS = ("NS_BOOT_FLOCK_ROOT", "NS_BOOT_LOCK_ROOT")


def roots_outside(env: dict, allowed: list, argv=()) -> list:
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
    def setUp(self):
        self._private = []
        self._violations = []
        base = self.enter_private()
        patcher = mock.patch.dict(
            os.environ,
            {
                "NS_BOOT_FLOCK_ROOT": str(base / "boot-flock"),
                "NS_BOOT_LOCK_ROOT": str(base / "legacy-lock"),
                "NS_BOOT_LOCK_POLL_S": "0.1",
            },
        )
        patcher.start()
        self.addCleanup(patcher.stop)
        os.environ.pop("NS_BOOT_ADMITTED", None)
        real_popen = subprocess.Popen

        def audited_popen(argv, *args, **kwargs):
            env = kwargs.get("env")
            self._violations += roots_outside(
                os.environ if env is None else env, self._private, argv
            )
            return real_popen(argv, *args, **kwargs)

        popen_patcher = mock.patch.object(subprocess, "Popen", audited_popen)
        popen_patcher.start()
        self.addCleanup(popen_patcher.stop)

    def tearDown(self):
        self.assertEqual(
            self._violations,
            [],
            "a spawn resolved a lock root outside the test's private directory",
        )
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
        root = lock.parent
        env = {
            **os.environ,
            "NS_BOOT_FLOCK_ROOT": str(lock),
            "NS_BOOT_LOCK_ROOT": str(root / "legacy-lock"),
            "NS_BOOT_LOCK_POLL_S": "0.1",
            **extra,
        }
        env.pop("NS_BOOT_ADMITTED", None)
        return env

    def run_gate(
        self, lock: Path, *command: str, timeout: int = 60, **extra
    ) -> subprocess.CompletedProcess:
        return subprocess.run(
            [sys.executable, str(SCRIPT), "--lock-root", str(lock), "--", *command],
            text=True,
            capture_output=True,
            timeout=timeout,
            env=self.env(lock, **extra),
        )

    def test_holds_and_releases_shared_boot_slot_around_command(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-flock"
            marker = Path(temp) / "observed"
            child = self.run_gate(
                lock,
                sys.executable,
                "-c",
                "import os, pathlib, sys; "
                "holders = sorted((pathlib.Path(sys.argv[2]) / 'holders').iterdir()); "
                "pathlib.Path(sys.argv[1]).write_text("
                "f'admitted={os.environ.get(\"NS_BOOT_ADMITTED\")}\\n' + "
                "(holders[0].read_text() if holders else ''))",
                str(marker),
                str(lock),
            )
            self.assertEqual(child.returncode, 0, child.stderr)
            text = marker.read_text()
            self.assertIn("admitted=shared", text)
            self.assertIn("mode=shared", text)
            self.assertIn("purpose=tools/gates.sh golden", text)
            self.assertEqual(list((lock / "holders").iterdir()), [])

    def test_golden_overlaps_concurrent_shared_boot(self):
        # #39: golden uses shared boot admission, so an unrelated headless boot is not blocked.
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-flock"
            ready = Path(temp) / "other-ready"
            other = subprocess.Popen(
                [
                    sys.executable,
                    str(SCRIPT.with_name("ns_flock.py")),
                    "run",
                    "--root",
                    str(lock),
                    "--mode",
                    "shared",
                    "--cap",
                    "6",
                    "--",
                    sys.executable,
                    "-c",
                    "import pathlib, sys, time; pathlib.Path(sys.argv[1]).write_text('1'); time.sleep(30)",
                    str(ready),
                ],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                env=self.env(lock),
            )
            try:
                deadline = time.monotonic() + READY_DEADLINE_S
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.05)
                self.assertTrue(ready.exists(), "concurrent shared holder did not start")
                res = self.run_gate(lock, sys.executable, "-c", "print('ok')", NS_HOST_WAIT="5")
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout.strip(), "ok")
            finally:
                other.kill()
                other.wait(timeout=30)

    def test_exclusive_holder_refuses_with_unmeasured_on_timeout(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-flock"
            ready = Path(temp) / "ex-ready"
            other = subprocess.Popen(
                [
                    sys.executable,
                    str(SCRIPT.with_name("ns_flock.py")),
                    "run",
                    "--root",
                    str(lock),
                    "--mode",
                    "exclusive",
                    "--cap",
                    "6",
                    "--",
                    sys.executable,
                    "-c",
                    "import pathlib, sys, time; pathlib.Path(sys.argv[1]).write_text('1'); time.sleep(30)",
                    str(ready),
                ],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                env=self.env(lock),
            )
            try:
                deadline = time.monotonic() + READY_DEADLINE_S
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.05)
                self.assertTrue(ready.exists(), "exclusive holder did not start")
                res = self.run_gate(lock, sys.executable, "-c", "raise SystemExit(99)", NS_HOST_WAIT="0")
                self.assertEqual(res.returncode, 75, res.stderr)
                self.assertIn("UNMEASURED", res.stderr)
            finally:
                other.kill()
                other.wait(timeout=30)

    def test_child_status_is_preserved_and_lock_released(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-flock"
            result = self.run_gate(lock, sys.executable, "-c", "raise SystemExit(7)")
            self.assertEqual(result.returncode, 7)
            self.assertEqual(list((lock / "holders").iterdir()), [])

    def test_signal_during_popen_is_deferred_then_forwarded(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-flock"
            fake = mock.Mock(pid=456789, poll=mock.Mock(return_value=0), wait=mock.Mock())
            fake_popen = mock.Mock(
                side_effect=lambda *_args, **_kwargs: (
                    os.kill(os.getpid(), GATE.signal.SIGTERM),
                    fake,
                )[1]
            )
            previous = (signal.getsignal(signal.SIGTERM), signal.getsignal(signal.SIGINT))
            try:
                with (
                    mock.patch.object(
                        sys, "argv", [str(SCRIPT), "--lock-root", str(lock), "--", "unused"]
                    ),
                    mock.patch.object(GATE.subprocess, "Popen", fake_popen),
                    mock.patch.object(GATE.os, "killpg") as killpg,
                ):
                    result = GATE.main()
            finally:
                signal.signal(signal.SIGTERM, previous[0])
                signal.signal(signal.SIGINT, previous[1])
            self.assertEqual(result, 128 + GATE.signal.SIGTERM)
            killpg.assert_called_once_with(fake.pid, GATE.signal.SIGTERM)
            fake.wait.assert_called_once_with(timeout=0.25)

    def test_signal_after_spawn_stops_child_and_releases_lock(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-flock"
            ready = Path(temp) / "child-ready"
            wrapper = subprocess.Popen(
                [
                    sys.executable,
                    str(SCRIPT),
                    "--lock-root",
                    str(lock),
                    "--",
                    sys.executable,
                    "-c",
                    "import pathlib,sys,time; pathlib.Path(sys.argv[1]).write_text('ready'); time.sleep(30)",
                    str(ready),
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                env=self.env(lock),
            )
            try:
                deadline = time.monotonic() + READY_DEADLINE_S
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(ready.exists(), "child did not start")
                wrapper.send_signal(GATE.signal.SIGTERM)
                _stdout, stderr = wrapper.communicate(timeout=POST_READY_BOUND_S)
                self.assertEqual(wrapper.returncode, 128 + GATE.signal.SIGTERM, stderr)
                # Kernel drops flock immediately on SIGKILL even if advisory holders/<pid> remains.
                probe = subprocess.run(
                    [
                        sys.executable,
                        str(SCRIPT.with_name("ns_flock.py")),
                        "run",
                        "--root",
                        str(lock),
                        "--mode",
                        "exclusive",
                        "--wait",
                        "0",
                        "--",
                        "true",
                    ],
                    capture_output=True,
                    text=True,
                    timeout=15,
                    env=self.env(lock),
                )
                self.assertEqual(probe.returncode, 0, probe.stderr)
            finally:
                if wrapper.poll() is None:
                    wrapper.kill()
                    wrapper.wait(timeout=30)

    def test_signal_escalates_when_child_ignores_sigterm(self):
        with self.private_dir() as temp:
            lock = Path(temp) / "boot-flock"
            ready = Path(temp) / "child-ready"
            wrapper = subprocess.Popen(
                [
                    sys.executable,
                    str(SCRIPT),
                    "--lock-root",
                    str(lock),
                    "--",
                    sys.executable,
                    "-c",
                    "import pathlib,signal,sys,time; signal.signal(signal.SIGTERM,signal.SIG_IGN); "
                    "pathlib.Path(sys.argv[1]).write_text('ready'); time.sleep(30)",
                    str(ready),
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                env=self.env(lock),
            )
            try:
                deadline = time.monotonic() + READY_DEADLINE_S
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(ready.exists(), "child did not start")
                wrapper.send_signal(GATE.signal.SIGTERM)
                _stdout, stderr = wrapper.communicate(timeout=POST_READY_BOUND_S)
                self.assertEqual(wrapper.returncode, 128 + GATE.signal.SIGTERM, stderr)
                # Kernel drops flock immediately on SIGKILL even if advisory holders/<pid> remains.
                probe = subprocess.run(
                    [
                        sys.executable,
                        str(SCRIPT.with_name("ns_flock.py")),
                        "run",
                        "--root",
                        str(lock),
                        "--mode",
                        "exclusive",
                        "--wait",
                        "0",
                        "--",
                        "true",
                    ],
                    capture_output=True,
                    text=True,
                    timeout=15,
                    env=self.env(lock),
                )
                self.assertEqual(probe.returncode, 0, probe.stderr)
            finally:
                if wrapper.poll() is None:
                    wrapper.kill()
                    wrapper.wait(timeout=30)

    # Modules that mention ss-slot-boot.sh / golden_path_gate without starting real host waits.
    EXEMPT_FROM_LEASE_ROOT = {
        "test_arming_receipts",
        "test_ddmin",
        "test_ns_load_ab",
        "test_qemu_ladder922",
        "test_rage128ps_census_guest_exit",
        "test_sheep_baseline",
        "test_sheep_lifecycle",
        "test_sheep_profiles",
        "test_sheep_runs",
        "test_siliconsheep_bundle_resources",
        "test_ss_screen_verdict",
        "test_ss_visual_capture_region",
        "test_vmon_census",
        "test_window_title",
    }

    def test_modules_that_start_the_slot_wrapper_isolate_the_boot_lock_root(self):
        offenders = []
        for path in sorted(SCRIPT.parent.glob("test_*.py")):
            text = path.read_text(encoding="utf-8")
            starts_wrapper = any(
                token in text for token in ("ss-slot-boot.sh", "SLOT_BOOT", "golden_path_gate.py")
            )
            isolates = any(
                v in text
                for v in ("NS_BOOT_FLOCK_ROOT", "NS_BOOT_SHARED_ROOT", "NS_HOST_EXCLUSIVE_ROOT")
            )
            if starts_wrapper and not isolates and path.stem not in self.EXEMPT_FROM_LEASE_ROOT:
                offenders.append(path.name)
        self.assertEqual(offenders, [])


if __name__ == "__main__":
    unittest.main()
