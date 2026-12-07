#!/usr/bin/env python3
"""Actual LaunchOwner and wrapper FD tests; synthetic files, no emulator/guest."""
import argparse
import fcntl
import importlib.machinery
import importlib.util
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import types
import unittest

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent.parent
BINARY = ROOT / "SheepShaver/src/machine/test_nvram_launch_owner"
FIXTURES = ROOT / "docs/newworld-boot/fixtures"
ID = "0123456789abcdef0123456789abcdef"
TX = "fedcba9876543210fedcba9876543210"
DIGEST = "6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571"


def load_sheep():
    loader = importlib.machinery.SourceFileLoader("sheep_nvram_fd_fixture", str(TOOLS / "sheep"))
    spec = importlib.util.spec_from_loader(loader.name, loader)
    module = importlib.util.module_from_spec(spec)
    sys.modules[loader.name] = module
    loader.exec_module(module)
    return module


def wrapper_runner(command):
    sheep = load_sheep()
    return sheep.run_child(command, {})


class NvramLaunchFd(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        subprocess.run(["make", "-C", str(BINARY.parent), BINARY.name], check=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="ns-owner-wrapper-")
        self.root = Path(self.temp.name)
        self.bundle = self.root / "vm.sheepvm"
        self.state = self.bundle / "nvram-state"
        self.state.mkdir(parents=True)
        for source, target in [("nvram-creation-intent-v1.bin", "creation.intent.v1"),
                               ("nvram-identity-v1.json", "identity.json"),
                               ("nvram-creation-v1.json", "creation.json")]:
            (self.state / target).write_bytes((FIXTURES / source).read_bytes())
        self.lock = os.open(self.bundle / ".storage.lock", os.O_RDWR | os.O_CREAT, 0o600)
        fcntl.flock(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        self.fd = fcntl.fcntl(self.lock, fcntl.F_DUPFD_CLOEXEC, 64)
        self.process = None
        self.env = {**os.environ, "NS_NVRAM_TEST_CONTROL_DIR": str(self.root),
                    "NS_SLOTS_ROOT": str(self.root / "slots"),
                    "NS_HOST_EXCLUSIVE_ROOT": str(self.root / "host-exclusive"),
                    "NS_SLOT_ALLOW_NO_DISK": "1", "NS_SLOT_DUMP_GRACE": "1",
                    "NS_SLOT_STREAM_BOOTLOG": "1", "NS_SLOT_CRASH_REPORT_WAIT": "0"}
        self.prefs = self.root / "prefs"
        self.prefs.write_text("machine newworld\n")

    def close_parent_fds(self):
        for attr in ("lock", "fd"):
            value = getattr(self, attr)
            if value is not None:
                os.close(value)
                setattr(self, attr, None)

    def busy(self):
        probe = os.open(self.bundle / ".storage.lock", os.O_RDWR)
        try:
            try:
                fcntl.flock(probe, fcntl.LOCK_EX | fcntl.LOCK_NB)
                return False
            except BlockingIOError:
                return True
        finally:
            os.close(probe)

    def wait_for(self, predicate, description, seconds=30):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if predicate():
                return
            if self.process is not None and self.process.poll() is not None:
                # An exited wrapper can leave a correctly owned engine alive in
                # abrupt-parent tests; only readiness absence makes this fail.
                if description.startswith("engine ready"):
                    out, err = self.process.communicate(timeout=30)
                    self.fail(f"{description}: wrapper exited {self.process.returncode}\n{out}\n{err}")
            time.sleep(0.02)
        self.fail(f"Timed out waiting for {description}")

    def engine_args(self):
        return ["--launch-owner-helper", "--nvram-id", ID,
                "--nvram-context-sha256", DIGEST, "--nvram-store-dir", str(self.state),
                "--nvram-transition-fd", str(self.fd), "--nvram-create-transaction", TX]

    def spawn(self, *, slot=False):
        command = [str(BINARY), *self.engine_args()]
        if slot:
            command = [str(TOOLS / "ss-slot-boot.sh"), "--slot", "0", "--timeout", "300",
                       "--grace", "1", "--binary", str(BINARY), "--prefs", str(self.prefs),
                       "--", *self.engine_args()]
            command = [sys.executable, str(Path(__file__).resolve()), "--wrapper-runner",
                       json.dumps(command)]
        self.process = subprocess.Popen(command, pass_fds=(self.fd,), env=self.env,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                        start_new_session=True)

    def release_and_wait(self):
        (self.root / "release").touch()
        out, err = self.process.communicate(timeout=30)
        self.assertEqual(self.process.returncode, 0, out + err)
        self.wait_for(lambda: not self.busy(), "all intended holders closed", seconds=10)

    def test_direct_exec_retains_real_owner_after_parent_closes(self):
        self.spawn()
        self.wait_for(lambda: (self.root / "ready1.pid").exists(), "engine ready direct")
        self.close_parent_fds()
        self.assertTrue(self.busy())
        self.release_and_wait()

    def test_python_slot_chain_closes_helpers_and_preserves_owner(self):
        self.spawn(slot=True)
        self.wait_for(lambda: (self.root / "ready1.pid").exists(), "engine ready slot")
        self.close_parent_fds()
        self.assertTrue(self.busy())
        self.release_and_wait()

    def test_signal_forwarding_reaps_owned_engine_and_helpers(self):
        self.spawn(slot=True)
        self.wait_for(lambda: (self.root / "ready1.pid").exists(), "engine ready signal")
        self.close_parent_fds()
        self.process.terminate()
        out, err = self.process.communicate(timeout=30)
        self.assertEqual(self.process.returncode, 130, out + err)
        self.wait_for(lambda: not self.busy(), "signal cleanup released holders", seconds=10)

    def test_abrupt_python_exit_does_not_release_live_engine(self):
        self.spawn(slot=True)
        self.wait_for(lambda: (self.root / "ready1.pid").exists(), "engine ready abrupt")
        self.close_parent_fds()
        self.process.kill()  # Exact owned Python process, bypassing its handlers.
        self.process.wait(timeout=10)
        self.assertTrue(self.busy())
        (self.root / "release").touch()
        self.process.communicate(timeout=30)  # Descendants close inherited output pipes.
        self.wait_for(lambda: not self.busy(), "orphan wrapper/engine finished", seconds=10)

    def test_transport_rejects_unknown_duplicate_partial_wrong_inode_fd(self):
        sheep = load_sheep()
        command = [str(BINARY), *self.engine_args()]
        self.assertEqual(sheep.nvram_transition_fds(command), (self.fd,))
        self.assertFalse(os.get_inheritable(self.fd))
        for bad in [command + ["--nvram-unknown", "1"], command + ["--nvram-id", ID],
                    command[:-2], [str(BINARY), "--nvram-transition-fd", str(self.fd)]]:
            # command[:-2] only removes optional creation transaction: it is a
            # complete existing-device handoff, so it is deliberately admitted.
            if bad == command[:-2]:
                self.assertEqual(sheep.nvram_transition_fds(bad), (self.fd,))
            else:
                with self.assertRaises(ValueError):
                    sheep.nvram_transition_fds(bad)
        other = os.open(self.root / "other", os.O_RDWR | os.O_CREAT, 0o600)
        duplicate = fcntl.fcntl(other, fcntl.F_DUPFD_CLOEXEC, 64)
        try:
            wrong = command.copy(); wrong[wrong.index("--nvram-transition-fd") + 1] = str(duplicate)
            with self.assertRaises(ValueError):
                sheep.nvram_transition_fds(wrong)
        finally:
            os.close(duplicate); os.close(other)

    def tearDown(self):
        (self.root / "release").touch()
        if self.process is not None:
            if self.process.poll() is None:
                self.process.terminate()
            try:
                self.process.communicate(timeout=15)
            except subprocess.TimeoutExpired:
                # Even an abruptly dead Python parent can leave descendants.
                # Popen created this private session exclusively for the fixture;
                # never select by executable name or touch a shared slot/session.
                os.killpg(self.process.pid, signal.SIGKILL)
                self.process.communicate(timeout=10)
        self.close_parent_fds()
        self.temp.cleanup()


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--wrapper-runner":
        raise SystemExit(wrapper_runner(json.loads(sys.argv[2])))
    unittest.main()
