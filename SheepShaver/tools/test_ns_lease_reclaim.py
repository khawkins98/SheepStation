#!/usr/bin/env python3
"""Cross-caller lease regression tests. Every lock and fixture process is test-owned."""
import errno
import fcntl
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parent
HELPER = TOOLS / "ns_lease_reclaim.py"
E2E = TOOLS.parent / "e2e"
# HANG BOUND, not a latency assertion: it turns a stuck child into a test failure
# instead of a hung suite. On shared Contabo runners (6 vCPUs, 4-way fanout),
# ns-boot-lock.sh startup + 3 Python helper spawns + 2 pgrep calls exceeded 15 s
# (runs 47368989208 and 47383648410). Match test_slot_boot_dry_run.py.
HANG_S = 120

sys.path.insert(0, str(TOOLS))
import ns_lease_reclaim as R  # noqa: E402


def dead_pid() -> int:
    p = subprocess.Popen(["true"])
    p.wait(timeout=30)
    return p.pid


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.t = Path(self.tmp.name)
        self.hostx = self.t / "hostx"
        self.hostx.mkdir()
        self.lock = self.hostx / "lock"
        self.hook = self.t / "hook"
        self.hook.mkdir()
        self.procs = []
        self.env = {**os.environ,
                    "NS_HOST_EXCLUSIVE_ROOT": str(self.hostx),
                    "NS_BOOT_LOCK_ROOT": str(self.t / "bootlock"),
                    "NS_BOOT_SHARED_ROOT": str(self.t / "shared"),
                    "NS_BOOT_LOCK_RECLAIMS": str(self.t / "reclaims"),
                    "NS_GATES_LOCK_ROOT": str(self.t / "gates"),
                    "NS_SLOTS_ROOT": str(self.t / "slots"),
                    "NS_BOOT_ADMITTED": "",
                    "NS_BOOT_LOCK_POLL_S": "0.2",
                    # No real emulator may count as "running" for these private leases.
                    "NS_HOST_EXCLUSIVE_PGREP_NAME": "ns-lease-reclaim-no-such-emulator",
                    "NS_HOST_EXCLUSIVE_PGREP_QEMU": "ns-lease-reclaim-no-such-qemu",
                    "NS_LEASE_RECLAIM_TEST_HOOKS": "1",
                    "NS_LEASE_RECLAIM_TEST_PAUSE_DIR": str(self.hook)}

    def tearDown(self):
        for p in self.procs:
            if p.poll() is None:
                p.kill()
            p.wait(timeout=HANG_S)
            for s in (p.stdout, p.stderr):
                if s:
                    s.close()
        self.tmp.cleanup()

    def dead_lease(self, path=None):
        lock = path or self.lock
        lock.mkdir()
        (lock / "owner_pid").write_text(f"{dead_pid()}\n")
        (lock / "token").write_text("old-token\n")
        return lock

    def popen(self, argv, env=None):
        p = subprocess.Popen(argv, env=env or self.env, text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.procs.append(p)
        return p

    def paused(self):
        return sorted(p.name.split(".")[1] for p in self.hook.glob("paused.*"))

    def wait_until(self, cond, timeout=HANG_S):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if cond():
                return True
            time.sleep(0.02)
        return False

    def stage(self, first, lock=None, wrapper_pid=None):
        """Let a second remover contend on the same inode before installing a new claim."""
        lock = lock or self.lock
        self.assertTrue(self.wait_until(lambda: self.paused() or first.poll() is not None), first.args)
        self.assertEqual(len(self.paused()), 1, first.args)
        cmd = ["hostx", str(lock)] if wrapper_pid is None else [
            "release-orphan", str(lock), str(wrapper_pid)]
        second = self.popen([sys.executable, str(HELPER), *cmd])
        self.assertEqual(second.wait(timeout=HANG_S), 1)
        self.assertEqual(len(self.paused()), 1, "second remover passed the inode lock")
        (self.hook / f"go.{self.paused()[0]}").touch()
        self.assertTrue(self.wait_until(lambda: not lock.exists()), first.args)
        lock.mkdir()
        owner = lock / ("owner_pid" if wrapper_pid is None else "owner")
        owner.write_text(f"{os.getpid()}\n" if wrapper_pid is None else f"pid={os.getpid()}\n")
        first.wait(timeout=HANG_S)
        self.assertTrue(owner.is_file(), "the next owner's record was removed")


class Helper(Case):
    def test_eperm_is_alive(self):
        with mock.patch.object(R.os, "kill", side_effect=PermissionError(errno.EPERM, "fixture")):
            self.assertTrue(R.pid_alive(123))
            self.dead_lease()
            self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
            self.assertTrue(self.lock.is_dir())

    def test_dead_owner_is_reclaimed_and_reported(self):
        self.dead_lease()
        removed, owner = R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)
        self.assertTrue(removed)
        self.assertRegex(owner, r"^[1-9][0-9]*$")
        self.assertFalse(self.lock.exists())

    def test_an_emulator_keeps_a_dead_owners_lease(self):
        self.dead_lease()
        self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: True)[0])

    def test_an_ownerless_claim_is_kept_through_its_publication_gap(self):
        self.lock.mkdir()
        self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
        os.utime(self.lock, (time.time() - 10,) * 2)
        self.assertEqual(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False), (True, "missing"))

    def test_uncertain_owner_is_preserved_even_after_grace(self):
        def hard_link(path):
            source = self.t / "source"
            source.write_text(f"{dead_pid()}\n")
            os.link(source, path)

        shapes = {
            "invalid": lambda path: path.write_text("not-a-pid\n"),
            "empty": lambda path: path.touch(),
            "oversized": lambda path: path.write_bytes(b"2" * 65),
            "unreadable": lambda path: (path.write_text(f"{dead_pid()}\n"), path.chmod(0)),
            "directory": lambda path: path.mkdir(),
            "fifo": lambda path: os.mkfifo(path),
            "symlink": lambda path: path.symlink_to(self.t / "missing"),
            "hard-link": hard_link,
        }
        for shape, setup in shapes.items():
            with self.subTest(shape=shape):
                self.lock.mkdir()
                setup(self.lock / "owner_pid")
                os.utime(self.lock, (time.time() - 60,) * 2)
                self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
                self.assertTrue(os.path.lexists(self.lock / "owner_pid"))
                shutil.rmtree(self.lock)

    def test_unknown_census_keeps_dead_owners_lease(self):
        self.dead_lease()
        with mock.patch.object(R.subprocess, "run", side_effect=FileNotFoundError):
            self.assertFalse(R.reclaim_dead_lease(self.lock)[0])
        self.assertTrue(self.lock.is_dir())

    def test_untrusted_parent_is_refused(self):
        self.dead_lease()
        self.hostx.chmod(0o777)
        self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
        self.assertTrue(self.lock.is_dir())

    def test_orphan_owner_pid_must_be_exact_and_unique(self):
        self.lock.mkdir()
        owner = self.lock / "owner"
        pid = dead_pid()
        for text in (f"xpid={pid}\n", f"pid={pid}\npid=1\n"):
            with self.subTest(owner=text):
                owner.write_text(text)
                self.assertFalse(R.release_orphaned_boot_lock(self.lock, pid))
                self.assertTrue(owner.exists())

    def test_a_busy_lock_keeps_the_lease(self):
        self.dead_lease()
        fd = os.open(self.lock, os.O_RDONLY)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX)
            self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
            self.assertTrue(self.lock.is_dir())
        finally:
            os.close(fd)

    def test_a_symlinked_lease_is_never_followed(self):
        target = self.t / "elsewhere"
        self.dead_lease(target)
        self.lock.symlink_to(target)
        self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
        self.assertEqual(sorted(p.name for p in target.iterdir()), ["owner_pid", "token"])

    def test_the_hook_needs_both_markers(self):
        for drop in ("NS_LEASE_RECLAIM_TEST_HOOKS", "NS_LEASE_RECLAIM_TEST_PAUSE_DIR"):
            with self.subTest(without=drop):
                self.dead_lease()
                env = {k: v for k, v in self.env.items() if k != drop}
                r = subprocess.run([sys.executable, str(HELPER), "hostx", str(self.lock)], env=env,
                                   capture_output=True, text=True, timeout=HANG_S)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(list(self.hook.iterdir()), [])

    def test_old_nonempty_ownerless_lease_is_kept(self):
        self.lock.mkdir()
        token = self.lock / "token"
        token.write_text("partial-token\n")
        old = time.time() - 10
        os.utime(self.lock, (old, old))
        self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
        self.assertEqual(token.read_text(), "partial-token\n")

    def test_old_ownerless_lease_with_late_published_owner_is_kept(self):
        self.lock.mkdir()
        old = time.time() - 10
        os.utime(self.lock, (old, old))
        lease = self.popen([sys.executable, str(HELPER), "hostx", str(self.lock)])
        self.assertTrue(self.wait_until(lambda: self.paused() or lease.poll() is not None), lease.args)
        self.assertEqual(len(self.paused()), 1)
        owner = self.lock / "owner_pid"
        owner.write_text(f"{os.getpid()}\n")
        (self.hook / f"go.{self.paused()[0]}").touch()
        self.assertEqual(lease.wait(timeout=HANG_S), 1)
        self.assertEqual(owner.read_text(), f"{os.getpid()}\n")

    def test_owner_published_at_final_rmdir_is_kept(self):
        self.lock.mkdir()
        old = time.time() - 10
        os.utime(self.lock, (old, old))
        owner = self.lock / "owner_pid"
        real_rmdir = os.rmdir

        def publish_then_remove(*args, **kwargs):
            owner.write_text(f"{os.getpid()}\n")
            return real_rmdir(*args, **kwargs)

        with mock.patch.object(R.os, "rmdir", side_effect=publish_then_remove):
            self.assertFalse(R.reclaim_dead_lease(self.lock, emulator_running=lambda: False)[0])
        self.assertEqual(owner.read_text(), f"{os.getpid()}\n")

    def test_helper_against_helper(self):
        self.dead_lease()
        first = self.popen([sys.executable, str(HELPER), "hostx", str(self.lock)])
        self.stage(first)
        self.assertEqual(first.returncode, 0)


class Callers(Case):
    """Stage each entry point against the actual shared helper."""

    def test_ns_boot_lock_hostx_reclaim(self):
        self.dead_lease()
        first = self.popen([str(TOOLS / "ns-boot-lock.sh"), "shared", "--wait", "3", "--", "true"])
        self.stage(first)
        self.assertIn("state=HOSTX-DEAD-OWNER", (self.t / "reclaims").read_text())

    def test_ns_boot_lock_refuses_a_replaced_host_lease_root(self):
        self.dead_lease()
        first = self.popen([str(TOOLS / "ns-boot-lock.sh"), "shared", "--wait", "2", "--", "true"])
        self.assertTrue(self.wait_until(lambda: self.paused() or first.poll() is not None), first.args)
        self.assertEqual(len(self.paused()), 1)
        retained = self.t / "retained"
        self.hostx.rename(retained)
        self.hostx.mkdir()
        self.dead_lease()
        (self.hook / f"go.{self.paused()[0]}").touch()
        self.assertNotEqual(first.wait(timeout=HANG_S), 0)
        self.assertTrue((retained / "lock" / "owner_pid").is_file())
        self.assertTrue((self.lock / "owner_pid").is_file())

    def test_ss_slot_boot_wait_for_host_exclusive(self):
        emulator = self.t / "fake-emulator"
        emulator.write_text("#!/bin/bash\necho 'PowerPC CPU emulator by lease-reclaim-test'\n")
        emulator.chmod(0o755)
        self.dead_lease()
        env = {**self.env, "NS_HOST_EXCLUSIVE_WAIT_SECONDS": "3", "NS_HOST_EXCLUSIVE_TOKEN": ""}
        first = self.popen([str(TOOLS / "ss-slot-boot.sh"), "--timeout", "0",
                            "--binary", str(emulator)], env=env)
        self.stage(first)

    def python_caller(self, body):
        code = f"import sys; sys.path[:0] = [{str(TOOLS)!r}, {str(E2E)!r}]\n" + body
        return self.popen([sys.executable, "-c", code])

    def test_run_newworld_reclaim_stale(self):
        self.dead_lease()
        body = ("import run_newworld as r\n"
                f"lease = r.HostExclusiveLease(idle_seconds=0, max_other_cpu=100, wait_seconds=1, root=r.Path({str(self.hostx)!r}))\n"
                "r._host_processes = lambda: {}\n"
                "print(lease._reclaim_stale())\n")
        first = self.python_caller(body)
        self.stage(first)
        self.assertEqual(first.communicate(timeout=120)[0].strip(), "True")

    def test_golden_path_gate_release_if_orphaned(self):
        boot_lock = self.t / "bootlock"
        pid = dead_pid()
        boot_lock.mkdir()
        (boot_lock / "owner").write_text(f"pid={pid}\nmode=exclusive\n")
        body = ("import golden_path_gate as g\n"
                f"g.release_if_orphaned(g.Path({str(boot_lock)!r}), {pid})\n")
        first = self.python_caller(body)
        self.stage(first, lock=boot_lock, wrapper_pid=pid)


class Owners(Case):
    def test_run_newworld_releases_only_its_own_lease(self):
        sys.path.insert(0, str(E2E))
        import run_newworld as r
        lease = r.HostExclusiveLease(idle_seconds=0, max_other_cpu=100, wait_seconds=1, root=self.hostx,
                                     admit_busy=True)
        with mock.patch.object(r, "_thermal_snapshot", return_value="fixture"), \
                mock.patch.dict(os.environ, self.env, clear=True):
            with lease:
                self.assertTrue((self.lock / "token").is_file())
            self.assertFalse(self.lock.exists(), "the owner should release its lease")
            self.lock.mkdir()
            (self.lock / "owner_pid").write_text(f"{os.getpid()}\n")
            (self.lock / "token").write_text("replacement-token\n")
            lease.__exit__(None, None, None)
        self.assertEqual((self.lock / "token").read_text(), "replacement-token\n")


if __name__ == "__main__":
    unittest.main()
