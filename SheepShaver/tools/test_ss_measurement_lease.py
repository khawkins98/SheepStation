"""Offline ownership checks for the idle and input-latency launchers (#2038)."""
import os
import select
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch

import ss_measurement_lease as lease


def _read_line_bounded(stream, timeout_s: float = 30.0) -> str:
    """Read one line from a pipe FD under a monotonic deadline without TextIO over-read."""
    fd = stream.fileno()
    buf = bytearray()
    deadline = time.monotonic() + timeout_s
    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            raise TimeoutError(
                f"pipe read timed out after {timeout_s:g}s (partial={bytes(buf)!r})"
            )
        ready, _, _ = select.select([fd], [], [], left)
        if not ready:
            raise TimeoutError(
                f"pipe read timed out after {timeout_s:g}s (partial={bytes(buf)!r})"
            )
        # Read 1 byte at a time so TextIOWrapper never buffers past the newline.
        chunk = os.read(fd, 1)
        if not chunk:
            break
        buf.extend(chunk)
        if chunk == b"\n":
            break
    return bytes(buf).decode(errors="replace")


class FakeProcess:
    pid = 100

    def poll(self):
        return None


class LeaseIdentityTests(unittest.TestCase):
    def make_slot(self, root: Path, slot: int, wrapper: int, emulator: int,
                  label: str, start: int) -> Path:
        directory = root / f"slot{slot}" / "runs" / f"20260927-120000.{wrapper}"
        directory.mkdir(parents=True)
        (directory / "launch").write_text(f"label={label}\n")
        (directory / "boot.log").write_text(f"log-for-{wrapper}\n")
        (directory.parents[1] / "lease").write_text(
            f"label={label}\nwrapper_pid={wrapper}\nemu_pid={emulator}\n"
            f"start={start}\nrundir={directory}\n")
        return directory

    def test_same_second_foreign_newer_run_is_never_selected(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            ours = self.make_slot(root, 2, 101, 102, "same-label", 1790503200)
            foreign = self.make_slot(root, 5, 201, 202, "same-label", 1790503200)
            # The foreign directory is deliberately newer and shares the label
            # and second; only the launcher process tree distinguishes the runs.
            foreign.touch()
            rows = {100: (1, "S"), 101: (100, "S"), 102: (101, "S"),
                    200: (1, "S"), 201: (200, "S"), 202: (201, "S")}
            with patch.object(lease, "_processes", return_value=rows):
                identity = lease.wait_for_run(FakeProcess(), "same-label", 1790503200,
                                              root=root, timeout=0.1)
                self.assertEqual(identity.rundir, ours)
                self.assertEqual(identity.read_log(), "log-for-101\n")
                with patch.object(lease.os, "kill") as kill:
                    identity.terminate()
                    kill.assert_called_once_with(101, 15)

    def test_lease_rollover_refuses_before_log_or_signal(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.make_slot(root, 2, 101, 102, "ours", 1790503200)
            rows = {100: (1, "S"), 101: (100, "S"), 102: (101, "S"),
                    201: (1, "S"), 202: (201, "S")}
            with patch.object(lease, "_processes", return_value=rows):
                identity = lease.wait_for_run(FakeProcess(), "ours", 1790503200,
                                              root=root, timeout=0.1)
                identity.path.write_text(identity.path.read_text().replace(
                    "wrapper_pid=101", "wrapper_pid=201"))
                with self.assertRaises(lease.LeaseError):
                    identity.read_log()
                with patch.object(lease.os, "kill") as kill:
                    with self.assertRaises(lease.LeaseError):
                        identity.terminate()
                    kill.assert_not_called()

    def test_old_start_and_dead_emulator_refuse(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.make_slot(root, 2, 101, 102, "ours", 1790503199)
            rows = {100: (1, "S"), 101: (100, "S"), 102: (101, "S")}
            with patch.object(lease, "_processes", return_value=rows):
                with self.assertRaises(lease.LeaseError):
                    lease.wait_for_run(FakeProcess(), "ours", 1790503200,
                                       root=root, timeout=0.1)
            path = root / "slot2" / "lease"
            path.write_text(path.read_text().replace("start=1790503199",
                                                    "start=1790503200"))
            rows[102] = (101, "Z")
            with patch.object(lease, "_processes", return_value=rows):
                with self.assertRaises(lease.LeaseError):
                    lease.wait_for_run(FakeProcess(), "ours", 1790503200,
                                       root=root, timeout=0.1)

    def test_refusal_stops_only_its_private_launcher_group(self):
        # Exercise the actual process-group contract without a guest or a slot.
        # The independent foreign process must survive our failed admission.
        parent_code = (
            "import subprocess,sys,time; "
            "child=subprocess.Popen([sys.executable,'-c','import time;time.sleep(60)']); "
            "print(child.pid,flush=True); time.sleep(60)"
        )
        own = subprocess.Popen([sys.executable, "-c", parent_code],
                               stdout=subprocess.PIPE, text=True,
                               start_new_session=True)
        foreign = subprocess.Popen([sys.executable, "-c", "import time;time.sleep(60)"],
                                   start_new_session=True)
        try:
            assert own.stdout is not None
            child_pid = int(_read_line_bounded(own.stdout, 30.0).strip())
            lease.stop_unadmitted_launcher(own)
            self.assertIsNotNone(own.poll())
            self.assertIsNone(foreign.poll())
            child_stat = subprocess.run(["ps", "-o", "stat=", "-p", str(child_pid)],
                                        capture_output=True, text=True, timeout=60).stdout.strip()
            self.assertTrue(not child_stat or child_stat.startswith("Z"), child_stat)
        finally:
            # The test owns these exact process groups; never clean up by name.
            for proc in (own, foreign):
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except (ProcessLookupError, PermissionError):
                    pass
                if proc.poll() is None:
                    proc.wait(timeout=5)
            if own.stdout is not None:
                own.stdout.close()

    def test_vnc_guard_refuses_missing_unreadable_or_changed_lease(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            path = root / "lease"
            code = lease.vnc_guard_source(path, 101, 102, 1790503200,
                                          root / "run", "own-label")
            child = "from pathlib import Path\n" + code + "\ncheck_lease()\n"
            good = ("wrapper_pid=101\nemu_pid=102\nstart=1790503200\n"
                    f"rundir={root / 'run'}\nlabel=own-label\n")
            path.write_text(good)
            self.assertEqual(subprocess.run([sys.executable, "-c", child],
                            capture_output=True, text=True, timeout=120).returncode, 0)
            path.unlink()
            missing = subprocess.run([sys.executable, "-c", child],
                                     capture_output=True, text=True, timeout=120)
            self.assertNotEqual(missing.returncode, 0)
            self.assertIn("LEASE_IDENTITY_LOST", missing.stderr)
            path.mkdir()  # read_text() raises for an unreadable identity file.
            unreadable = subprocess.run([sys.executable, "-c", child],
                                        capture_output=True, text=True, timeout=120)
            self.assertNotEqual(unreadable.returncode, 0)
            self.assertIn("LEASE_IDENTITY_LOST", unreadable.stderr)
            path.rmdir()
            path.write_bytes(b"\xff")
            malformed = subprocess.run([sys.executable, "-c", child],
                                       capture_output=True, text=True, timeout=120)
            self.assertNotEqual(malformed.returncode, 0)
            self.assertIn("LEASE_IDENTITY_LOST", malformed.stderr)
            path.write_text(good.replace("wrapper_pid=101", "wrapper_pid=201"))
            changed = subprocess.run([sys.executable, "-c", child],
                                     capture_output=True, text=True, timeout=120)
            self.assertNotEqual(changed.returncode, 0)
            self.assertIn("LEASE_IDENTITY_LOST", changed.stderr)

    def test_finished_launcher_is_not_signalled_after_pid_release(self):
        own = subprocess.Popen([sys.executable, "-c", "pass"],
                               start_new_session=True)
        own.wait(timeout=5)
        with patch.object(lease.os, "killpg") as kill_group:
            lease.stop_unadmitted_launcher(own)
            kill_group.assert_not_called()

    def test_launcher_without_private_group_refuses_group_signal(self):
        own = subprocess.Popen([sys.executable, "-c", "import time;time.sleep(60)"])
        try:
            with patch.object(lease.os, "killpg") as kill_group:
                with self.assertRaisesRegex(lease.LeaseError, "private process group"):
                    lease.stop_unadmitted_launcher(own)
                kill_group.assert_not_called()
            self.assertIsNotNone(own.poll())
        finally:
            if own.poll() is None:
                own.terminate()
                own.wait(timeout=5)


class ProcessCensusAndPipeTests(unittest.TestCase):
    def test_processes_timeout_raises_lease_error(self):
        with patch.object(
            lease.subprocess,
            "run",
            side_effect=subprocess.TimeoutExpired(["ps"], 30),
        ) as run_mock:
            with self.assertRaisesRegex(lease.LeaseError, "timed out"):
                lease._processes()
        self.assertEqual(run_mock.call_args.kwargs.get("timeout"), 30)

    def test_read_line_bounded_times_out_and_preserves_trailing_bytes(self):
        r_fd, w_fd = os.pipe()
        try:
            with os.fdopen(r_fd, "r", closefd=False) as reader:
                with self.assertRaises(TimeoutError):
                    _read_line_bounded(reader, 0.05)
        finally:
            os.close(r_fd)
            os.close(w_fd)

        r_fd, w_fd = os.pipe()
        try:
            os.write(w_fd, b"first\nsecond\n")
            os.close(w_fd)
            w_fd = -1
            with os.fdopen(r_fd, "r", closefd=False) as reader:
                self.assertEqual(_read_line_bounded(reader, 1.0), "first\n")
                self.assertEqual(os.read(reader.fileno(), 64), b"second\n")
        finally:
            if w_fd >= 0:
                os.close(w_fd)
            os.close(r_fd)


if __name__ == "__main__":
    unittest.main()
