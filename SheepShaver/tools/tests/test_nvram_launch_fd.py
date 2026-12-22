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

TOOLS = Path(__file__).resolve().parents[1]
ROOT = TOOLS.parent.parent
BINARY = ROOT / "SheepShaver/src/machine/test_nvram_launch_owner"
FIXTURES = ROOT / "docs/newworld-boot/fixtures"
ID = "0123456789abcdef0123456789abcdef"
TX = "fedcba9876543210fedcba9876543210"
DIGEST = "6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571"


def load_sheep():
    loader = importlib.machinery.SourceFileLoader("sheep_nvram_fd_fixture", str(TOOLS / "core/sheep"))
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

    def spawn(self, *, slot=False, admitted=False, stop_after_ready=False, env_extra=None):
        command = [str(BINARY), *self.engine_args()]
        if slot:
            slot_cmd = [str(TOOLS / "core/ss-slot-boot.sh"), "--slot", "0", "--timeout", "300",
                        "--grace", "1", "--binary", str(BINARY), "--prefs", str(self.prefs)]
            if stop_after_ready:
                slot_cmd.append("--stop-after-ready")
            slot_cmd.extend(["--", *self.engine_args()])
            if admitted:
                sheep = load_sheep()
                slot_cmd = sheep.admitted_command(slot_cmd, "test-nvram-fd-custody")
            command = [sys.executable, str(Path(__file__).resolve()), "--wrapper-runner",
                       json.dumps(slot_cmd)]
        env = {**self.env, **(env_extra or {})}
        if admitted:
            env.pop("NS_BOOT_ADMITTED", None)
            env.pop("NS_SHEEP_BOOT_NO_TOKEN", None)
            env["NS_BOOT_FLOCK_ROOT"] = str(self.root / "boot-flock")
            env["NS_BOOT_LOCK_ROOT"] = str(self.root / "legacy-lock")
            env["NS_BOOT_LOCK_POLL_S"] = "0.05"
        else:
            env["NS_BOOT_FLOCK_ROOT"] = str(self.root / "boot-flock")
            env["NS_BOOT_LOCK_ROOT"] = str(self.root / "legacy-lock")
        self.process = subprocess.Popen(command, pass_fds=(self.fd,), env=env,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                        start_new_session=True)

    def _pgid_processes(self, pgid):
        res = subprocess.run(
            ["ps", "-axo", "pgid=,pid=,stat="],
            capture_output=True, text=True, check=True, timeout=10,
        )
        pids = []
        for line in res.stdout.splitlines():
            parts = line.strip().split()
            if len(parts) < 3:
                continue
            p_pgid, p_pid, stat_s = int(parts[0]), int(parts[1]), parts[2]
            if p_pgid == pgid and not stat_s.startswith("Z"):
                pids.append(p_pid)
        if not pids:
            return []
        rows = []
        for pid in pids:
            cmd_res = subprocess.run(
                ["ps", "-ww", "-p", str(pid), "-o", "command="],
                capture_output=True, text=True, timeout=5,
            )
            if cmd_res.returncode == 0:
                rows.append((pid, cmd_res.stdout.strip()))
        return rows

    def _pids_holding_lock(self, pids):
        """Return {pid: [fd, ...]} for processes holding .storage.lock (by dev/ino or path)."""
        lock_path = (self.bundle / ".storage.lock").resolve()
        target_stat = os.stat(lock_path)
        target_id = (target_stat.st_dev, target_stat.st_ino)
        holders = {}
        if Path("/proc").is_dir():
            for pid in pids:
                fd_dir = Path(f"/proc/{pid}/fd")
                if not fd_dir.is_dir():
                    continue
                fds = []
                for entry in fd_dir.iterdir():
                    try:
                        st = os.stat(entry)
                    except OSError:
                        continue
                    if (st.st_dev, st.st_ino) == target_id:
                        fds.append(int(entry.name))
                if fds:
                    holders[pid] = sorted(fds)
            return holders
        if not pids:
            return holders
        res = subprocess.run(
            ["lsof", "-nP", "-p", ",".join(str(p) for p in pids), "-F", "pfn"],
            capture_output=True, text=True, timeout=10,
        )
        cur_pid = None
        cur_fd = None
        for line in res.stdout.splitlines():
            if not line:
                continue
            tag, val = line[0], line[1:]
            if tag == "p":
                cur_pid = int(val)
                cur_fd = None
            elif tag == "f":
                cur_fd = int(val) if val.isdigit() else None
            elif tag == "n" and cur_pid is not None and cur_fd is not None:
                try:
                    st = os.stat(val)
                except OSError:
                    continue
                if (st.st_dev, st.st_ino) == target_id:
                    holders.setdefault(cur_pid, []).append(cur_fd)
        return {pid: sorted(fds) for pid, fds in holders.items()}

    def _engine_exited(self, pid):
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return True
        res = subprocess.run(
            ["ps", "-o", "stat=", "-p", str(pid)],
            capture_output=True, text=True, timeout=5,
        )
        stat_s = res.stdout.strip()
        return not stat_s or stat_s.startswith("Z")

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

    def test_slot_chain_only_engine_holds_storage_lock_fd(self):
        # Negative + positive control for helpers spawned by ss-slot-boot.sh (including
        # pre-engine ns_flock.py hold-for-parent, follow_bootlog, watchdog, and STOP_PID).
        env_extra = dict(self.env)
        env_extra.pop("NS_BOOT_ADMITTED", None)
        env_extra.pop("NS_SHEEP_BOOT_NO_TOKEN", None)
        self.spawn(slot=True, admitted=False, stop_after_ready=True, env_extra=env_extra)
        self.wait_for(
            lambda: (self.root / "ready1.pid").exists()
            and bool((self.root / "ready1.pid").read_text().strip()),
            "engine ready direct slot",
        )
        engine_pid = int((self.root / "ready1.pid").read_text().strip())
        self.wait_for(
            lambda: any("hold-for-parent" in cmd for _, cmd in self._pgid_processes(self.process.pid))
            and any(".follow-until" in cmd for _, cmd in self._pgid_processes(self.process.pid)),
            "slot helpers active",
        )
        expected_fd = self.fd
        self.close_parent_fds()
        rows = self._pgid_processes(self.process.pid)
        holders = self._pids_holding_lock([pid for pid, _ in rows])
        cmds = dict(rows)
        self.assertIn(engine_pid, holders, f"engine did not hold lock: rows={rows}")
        self.assertEqual(holders[engine_pid], [expected_fd], f"unexpected engine FDs: {holders}")
        non_engine = {pid: (fds, cmds.get(pid, "")) for pid, fds in holders.items() if pid != engine_pid}
        self.assertEqual(
            non_engine, {},
            f"helpers/wrappers inherited .storage.lock FD: {non_engine}",
        )
        self.release_and_wait()

    def test_admitted_sheep_chain_only_engine_holds_storage_lock_fd(self):
        # Full Route (a): sheep.run_child -> ns-host-lease -> ns-boot-lock.sh -> ns_flock.py -> ss-slot-boot.sh -> engine.
        self.spawn(slot=True, admitted=True, stop_after_ready=True)
        self.wait_for(lambda: (self.root / "ready1.pid").read_text().strip().isdigit()
                      if (self.root / "ready1.pid").exists() else False, "engine ready admitted sheep")
        engine_pid = int((self.root / "ready1.pid").read_text().strip())
        self.wait_for(
            lambda: any("ns_flock.py" in cmd for _, cmd in self._pgid_processes(self.process.pid))
            and any(".follow-until" in cmd for _, cmd in self._pgid_processes(self.process.pid)),
            "admitted helpers active",
        )
        expected_fd = self.fd
        self.close_parent_fds()
        rows = self._pgid_processes(self.process.pid)
        holders = self._pids_holding_lock([pid for pid, _ in rows])
        cmds = dict(rows)
        self.assertIn(engine_pid, holders, f"engine did not hold lock: rows={rows}")
        self.assertEqual(holders[engine_pid], [expected_fd], f"unexpected engine FDs: {holders}")
        non_engine = {pid: (fds, cmds.get(pid, "")) for pid, fds in holders.items() if pid != engine_pid}
        self.assertEqual(
            non_engine, {},
            f"helpers/wrappers inherited .storage.lock FD on admitted route: {non_engine}",
        )
        self.release_and_wait()

    def test_lock_is_free_immediately_after_engine_exits_while_helper_runs(self):
        # Hold follow_bootlog paused via SIGSTOP while engine exits; .storage.lock must be FREE
        # at the moment the engine is gone even though the helper + wrappers are still alive.
        self.spawn(slot=True, admitted=True)
        self.wait_for(lambda: (self.root / "ready1.pid").exists(), "engine ready lock-free test")
        engine_pid = int((self.root / "ready1.pid").read_text().strip())
        follower_pid = None

        def find_follower():
            nonlocal follower_pid
            for pid, cmd in self._pgid_processes(self.process.pid):
                if ".follow-until" in cmd and "python" in cmd.lower():
                    follower_pid = pid
                    return True
            return False

        self.wait_for(find_follower, "follow_bootlog helper active")
        self.close_parent_fds()
        self.assertTrue(self.busy())
        try:
            os.kill(follower_pid, signal.SIGSTOP)
            (self.root / "release").touch()
            self.wait_for(lambda: self._engine_exited(engine_pid), "engine process exited", seconds=15)
            # Confirm helper and wrappers are still alive right now.
            live_cmds = dict(self._pgid_processes(self.process.pid))
            self.assertIn(follower_pid, live_cmds, "follower helper exited prematurely")
            self.assertFalse(
                self.busy(),
                f".storage.lock stayed held after engine exit while helpers were alive: {live_cmds}",
            )
        finally:
            try:
                os.kill(follower_pid, signal.SIGCONT)
            except ProcessLookupError:
                pass
        out, err = self.process.communicate(timeout=30)
        self.assertEqual(self.process.returncode, 0, out + err)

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
