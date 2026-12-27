"""Tests for ns-host-lease front-door classes: shared, exclusive, gui, status (#39)."""
from __future__ import annotations

import fcntl
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

TOOLS = Path(__file__).resolve().parents[1]
TOOL = TOOLS / "core/ns-host-lease"


class HostLeaseTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.env = {
            **os.environ,
            "NS_BOOT_FLOCK_ROOT": str(self.root / "boot-flock"),
            "NS_BOOT_LOCK_ROOT": str(self.root / "legacy-lock"),
            "NS_GATES_LOCK_ROOT": str(self.root / "gates-lock"),
            "NS_GUI_LOCK_ROOT": str(self.root / "gui-lock"),
            "NS_BOOT_LOCK_POLL_S": "0.1",
        }
        self.env.pop("NS_BOOT_ADMITTED", None)
        self.env.pop("NS_GUI_ADMITTED", None)
        self.env.pop("NS_GATES_SHARED_MAX", None)

    def run_lease(self, *args: str, env_extra: dict[str, str] | None = None, timeout: int = 30):
        env = {**self.env, **(env_extra or {})}
        return subprocess.run(
            [str(TOOL), *args],
            env=env,
            text=True,
            capture_output=True,
            timeout=timeout,
        )

    def test_shared_and_exclusive_boot_classes(self):
        r = self.run_lease("shared", "--purpose", "shared-smoke", "--", "echo", "hi")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "hi")

        r2 = self.run_lease("exclusive", "--purpose", "ex-smoke", "--", "echo", "ex")
        self.assertEqual(r2.returncode, 0, r2.stderr)
        self.assertEqual(r2.stdout.strip(), "ex")

    def test_gui_lock_is_independent_of_boot_pool_and_serializes_gui_runs(self):
        ready = self.root / "gui-ready"
        holder = subprocess.Popen(
            [
                str(TOOL),
                "gui",
                "--purpose",
                "tour-1",
                "--",
                sys.executable,
                "-c",
                "import pathlib, sys, time; pathlib.Path(sys.argv[1]).write_text('1'); time.sleep(30)",
                str(ready),
            ],
            env=self.env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            deadline = time.monotonic() + 15
            while not ready.exists() and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(ready.exists(), "gui holder did not start")

            # A second GUI holder must wait/refuse when wait=0.
            gui2 = self.run_lease("gui", "--wait", "0", "--refuse-rc", "75", "--", "true")
            self.assertEqual(gui2.returncode, 75, gui2.stderr)

            # A headless shared boot is NOT blocked by /tmp/ns-gui-lock!
            boot = self.run_lease("shared", "--wait", "0", "--purpose", "headless", "--", "echo", "free")
            self.assertEqual(boot.returncode, 0, boot.stderr)
            self.assertEqual(boot.stdout.strip(), "free")
        finally:
            holder.kill()
            holder.wait(timeout=30)

        # Nested gui lease inside an active parent holder passes through via ancestor PID
        # even when NS_GUI_ADMITTED is stripped, and NS_GUI_ADMITTED=1 also bypasses.
        nested = subprocess.run(
            [
                str(TOOL),
                "gui",
                "--wait",
                "5",
                "--purpose",
                "outer",
                "--",
                "env",
                "-u",
                "NS_GUI_ADMITTED",
                str(TOOL),
                "gui",
                "--wait",
                "0",
                "--refuse-rc",
                "75",
                "--",
                "echo",
                "nested-ok",
            ],
            env=self.env,
            text=True,
            capture_output=True,
            timeout=30,
        )
        self.assertEqual(nested.returncode, 0, nested.stderr)
        self.assertEqual(nested.stdout.strip(), "nested-ok")

        admitted = self.run_lease(
            "gui",
            "--wait",
            "0",
            "--",
            sys.executable,
            "-c",
            "import os; print(os.environ.get('NS_GUI_ADMITTED'))",
            env_extra={"NS_GUI_ADMITTED": "1"},
        )
        self.assertEqual(admitted.returncode, 0, admitted.stderr)
        self.assertEqual(admitted.stdout.strip(), "exclusive")

    def test_status_prints_all_three_pools(self):
        r = self.run_lease("status")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("boot pool", r.stdout)
        self.assertIn("gate lock", r.stdout)
        self.assertIn("gui focus lock", r.stdout)

    def test_status_uses_default_gates_cap_2_and_honors_env_override(self):
        gates_root = self.root / "gates-lock"
        gates_root.mkdir()
        r_default = self.run_lease("status")
        self.assertEqual(r_default.returncode, 0, r_default.stderr)
        self.assertIn(f"pool {gates_root}: FREE (shared cap 2)", r_default.stdout)

        r_override = self.run_lease("status", env_extra={"NS_GATES_SHARED_MAX": "3"})
        self.assertEqual(r_override.returncode, 0, r_override.stderr)
        self.assertIn(f"pool {gates_root}: FREE (shared cap 3)", r_override.stdout)

    def test_retired_gate_hold_subcommand_is_rejected(self):
        r = self.run_lease("gate-hold")
        self.assertEqual(r.returncode, 2)


# The child prints every descriptor open in it (an exact census, not a probe of chosen numbers),
# then the (dev, inode) behind the expected lease number. fstat over the whole descriptor table
# opens nothing itself, unlike listing /dev/fd. Run with -I -S so it imports nothing local.
_FD_CENSUS = (
    "import os, sys\n"
    "limit = min(os.sysconf('SC_OPEN_MAX'), 1 << 16)\n"
    "open_fds = []\n"
    "for n in range(limit):\n"
    "    try:\n"
    "        os.fstat(n)\n"
    "    except OSError:\n"
    "        continue\n"
    "    open_fds.append(n)\n"
    "print(' '.join(map(str, open_fds)))\n"
    "lease = int(sys.argv[1])\n"
    "try:\n"
    "    st = os.fstat(lease); print(lease, st.st_dev, st.st_ino)\n"
    "except OSError:\n"
    "    print(lease, 'closed')\n"
)


class LaunchFdRelayTests(unittest.TestCase):
    """#81: the boot front door must carry the native NVRAM lease FD to the engine, and only it.

    `sheep boot` hands the bundle's `.storage.lock` to the engine as `--nvram-transition-fd N`
    (N >= 64) through Popen(pass_fds=...), then relays via ns-host-lease -> ns-boot-lock.sh ->
    ns_flock.py run. Since #42 that last hop spawned with Python's default close_fds=True and
    dropped N, so the engine's LaunchOwner refused (`make e2e` EXIT=70).
    Positive control: the lease FD reaches the command, naming the same inode, on every route
    (fresh shared admission, pass-through under an ancestor's NS_BOOT_ADMITTED, fresh exclusive,
    and the `gui` lock that golden/WebView journeys run under).
    Negative control: the command's whole descriptor table is exactly {0, 1, 2, lease}. The relay
    now spawns with close_fds=False, so any pool lock, holder-metadata or directory descriptor
    it left inheritable would appear here and fail the test.
    Not established here: the engine's own admission checks (test_nvram_launch_owner).
    """

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.env = {
            **os.environ,
            "NS_BOOT_FLOCK_ROOT": str(self.root / "boot-flock"),
            "NS_BOOT_LOCK_ROOT": str(self.root / "legacy-lock"),
            "NS_GUI_LOCK_ROOT": str(self.root / "gui-lock"),
            "NS_BOOT_LOCK_POLL_S": "0.1",
        }
        self.env.pop("NS_BOOT_ADMITTED", None)
        self.env.pop("NS_GUI_ADMITTED", None)
        self.env.pop("NS_GATES_SHARED_MAX", None)
        lock = self.root / ".storage.lock"
        lock.write_bytes(b"")
        opened = os.open(lock, os.O_RDWR | os.O_CLOEXEC)
        # Dedicated FD >= 64, allocated like the creator's F_DUPFD_CLOEXEC (never clobbers one).
        self.lease = fcntl.fcntl(opened, fcntl.F_DUPFD_CLOEXEC, 64)
        os.close(opened)
        self.addCleanup(os.close, self.lease)
        st = os.fstat(self.lease)
        self.expected = f"{self.lease} {st.st_dev} {st.st_ino}"

    def relay(self, mode: str, env_extra: dict[str, str] | None = None) -> list[str]:
        census = [sys.executable, "-I", "-S", "-c", _FD_CENSUS, str(self.lease)]
        r = subprocess.run(
            [str(TOOL), mode, "--purpose", "fd-relay", "--", *census],
            env={**self.env, **(env_extra or {})}, text=True, capture_output=True,
            stdin=subprocess.DEVNULL, timeout=30, pass_fds=(self.lease,),
        )
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.splitlines()

    def check(self, lines: list[str]) -> None:
        self.assertEqual(lines[0].split(), ["0", "1", "2", str(self.lease)],
                         "the command's descriptors are not exactly stdio plus the NVRAM lease")
        self.assertEqual(lines[1], self.expected, "the NVRAM lease FD did not reach the command")

    def test_fresh_shared_admission_forwards_lease_fd(self):
        self.check(self.relay("shared"))

    def test_passthrough_under_parent_admission_forwards_lease_fd(self):
        # The `make e2e` route: NS_E2E_ADMIT already holds a shared boot token.
        self.check(self.relay("shared", {"NS_BOOT_ADMITTED": "shared"}))

    def test_fresh_exclusive_admission_forwards_lease_fd(self):
        self.check(self.relay("exclusive"))

    def test_gui_lock_forwards_lease_fd(self):
        # The golden-path / WebView route (`ns-host-lease gui`, run_golden_path.py, mk/e2e.mk).
        self.check(self.relay("gui"))


if __name__ == "__main__":
    unittest.main()
