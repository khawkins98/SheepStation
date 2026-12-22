#!/usr/bin/env python3
"""Unit tests for SheepShaver/tools/ns_flock.py (#39, #3021 hardened kernel flock)."""
from __future__ import annotations

import os
import signal
import stat
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
NS_FLOCK = TOOLS_DIR / "core/ns_flock.py"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import ns_flock  # noqa: E402


def _run_cli(*args: str, env: dict[str, str] | None = None, timeout: float = 20.0):
    merged = dict(os.environ)
    merged.pop("NS_BOOT_ADMITTED", None)
    if env:
        merged.update(env)
    return subprocess.run(
        [sys.executable, "-I", "-S", str(NS_FLOCK), *args],
        env=merged,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def _popen_cli(*args: str, env: dict[str, str] | None = None):
    merged = dict(os.environ)
    merged.pop("NS_BOOT_ADMITTED", None)
    if env:
        merged.update(env)
    return subprocess.Popen(
        [sys.executable, "-I", "-S", str(NS_FLOCK), *args],
        env=merged,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        text=True,
    )


def _close_proc(p: subprocess.Popen, *, kill_only: bool = False) -> str:
    if p.poll() is None:
        if kill_only:
            p.kill()
        else:
            p.terminate()
    err = ""
    if kill_only:
        p.wait(timeout=5)
        if p.stderr is not None:
            p.stderr.close()
        return err
    try:
        _, err = p.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait(timeout=5)
        if p.stderr is not None:
            p.stderr.close()
    return err or ""


class TestNsFlockSecurity3021(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="ns-flock-sec-")
        self.base = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def test_refuses_parent_traversal(self) -> None:
        res = _run_cli(
            "run", "--root", str(self.base / "a/../b"), "--mode", "exclusive", "--", "true"
        )
        self.assertEqual(res.returncode, 2)
        self.assertIn("parent traversal", res.stderr)

    def test_refuses_symlink_at_lock_file(self) -> None:
        root = self.base / "pool"
        root.mkdir(mode=0o755)
        os.chmod(root, 0o1777)
        victim = self.base / "victim.txt"
        victim.write_text("untouched\n")
        os.symlink(victim, root / "lock")
        res = _run_cli(
            "run", "--root", str(root), "--mode", "exclusive", "--wait", "1", "--", "true"
        )
        self.assertEqual(res.returncode, 2)
        self.assertEqual(victim.read_text(), "untouched\n")

    def test_refuses_fifo_at_lock_file_without_blocking(self) -> None:
        root = self.base / "pool-fifo"
        root.mkdir(mode=0o755)
        os.chmod(root, 0o1777)
        os.mkfifo(root / "lock")
        t0 = time.monotonic()
        res = _run_cli(
            "run", "--root", str(root), "--mode", "exclusive", "--wait", "1", "--", "true",
            timeout=5.0,
        )
        elapsed = time.monotonic() - t0
        self.assertEqual(res.returncode, 2)
        self.assertLess(elapsed, 3.0)

    def test_refuses_hardlink_at_lock_file(self) -> None:
        root = self.base / "pool-hl"
        root.mkdir(mode=0o755)
        os.chmod(root, 0o1777)
        victim = self.base / "victim-hl.txt"
        victim.write_text("secret\n")
        os.link(victim, root / "lock")
        res = _run_cli(
            "run", "--root", str(root), "--mode", "exclusive", "--wait", "1", "--", "true"
        )
        self.assertEqual(res.returncode, 2)
        self.assertEqual(victim.read_text(), "secret\n")

    def test_refuses_world_writable_non_sticky_ancestor(self) -> None:
        bad_parent = self.base / "open"
        bad_parent.mkdir()
        os.chmod(bad_parent, 0o777)
        try:
            res = _run_cli(
                "run", "--root", str(bad_parent / "pool"), "--mode", "exclusive", "--", "true"
            )
            self.assertEqual(res.returncode, 2)
            self.assertIn("unsafe ancestor", res.stderr)
        finally:
            os.chmod(bad_parent, 0o755)

    def test_claim_port_lock_refuses_symlink_and_excludes_second_claimer(self) -> None:
        root = self.base / "ports"
        root.mkdir()
        os.chmod(root, 0o1777)
        victim = self.base / "port-victim"
        victim.write_text("orig\n")
        os.symlink(victim, root / "5999.lock")
        self.assertIsNone(ns_flock.claim_port_lock(root, 5999))
        self.assertEqual(victim.read_text(), "orig\n")

        fd = ns_flock.claim_port_lock(root, 5998)
        self.assertIsNotNone(fd)
        try:
            # Second process must not claim the same port while held.
            probe = subprocess.run(
                [
                    sys.executable, "-c",
                    f"import sys; sys.path.insert(0, {str(TOOLS_DIR)!r}); "
                    f"import ns_flock; from pathlib import Path; "
                    f"sys.exit(0 if ns_flock.claim_port_lock(Path({str(root)!r}), 5998) is None else 1)",
                ],
                capture_output=True,
                text=True,
                timeout=30,
            )
            self.assertEqual(probe.returncode, 0, probe.stderr)
        finally:
            os.close(fd)


class TestNsFlockConcurrency(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="ns-flock-conc-")
        self.root = Path(self._tmp.name) / "pool"

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def test_shared_cap_six_admits_six_and_refuses_seventh(self) -> None:
        ready_dir = Path(self._tmp.name) / "ready"
        ready_dir.mkdir()
        procs = []
        try:
            for i in range(6):
                marker = ready_dir / f"r{i}"
                p = _popen_cli(
                    "run", "--root", str(self.root), "--mode", "shared", "--cap", "6",
                    "--poll", "0.05", "--purpose", f"worker-{i}", "--",
                    sys.executable, "-c",
                    f"import pathlib, time; pathlib.Path({str(marker)!r}).write_text('ok'); time.sleep(30)",
                )
                procs.append(p)
            deadline = time.monotonic() + 20.0
            while len(list(ready_dir.iterdir())) < 6 and time.monotonic() < deadline:
                time.sleep(0.05)
            ready_files = sorted(p.name for p in ready_dir.iterdir())
            if len(ready_files) < 6:
                errs = [f"p{i}(rc={p.poll()}): {_close_proc(p)}" for i, p in enumerate(procs)]
                self.fail(f"only {len(ready_files)}/6 ready ({ready_files}); procs:\n" + "\n".join(errs))
            self.assertEqual(len(ready_files), 6)

            seventh = _run_cli(
                "run", "--root", str(self.root), "--mode", "shared", "--cap", "6",
                "--wait", "0.3", "--poll", "0.05", "--refuse-rc", "76", "--", "true",
            )
            self.assertEqual(seventh.returncode, 76)
        finally:
            for p in procs:
                _close_proc(p)

    def test_sigkill_releases_lock_immediately(self) -> None:
        marker = Path(self._tmp.name) / "held"
        holder = _popen_cli(
            "run", "--root", str(self.root), "--mode", "exclusive", "--poll", "0.05", "--",
            sys.executable, "-c",
            f"import pathlib, time; pathlib.Path({str(marker)!r}).write_text('ok'); time.sleep(3)",
        )
        try:
            deadline = time.monotonic() + 5.0
            while not marker.exists() and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(marker.exists())
            holder.kill()
            _close_proc(holder, kill_only=True)

            t0 = time.monotonic()
            nxt = _run_cli(
                "run", "--root", str(self.root), "--mode", "exclusive",
                "--wait", "3", "--poll", "0.05", "--", "true",
            )
            elapsed = time.monotonic() - t0
            self.assertEqual(nxt.returncode, 0, nxt.stderr)
            self.assertLess(elapsed, 2.0)
        finally:
            _close_proc(holder, kill_only=True)

    def test_exclusive_drains_shared_and_blocks_later_shared_fifo(self) -> None:
        m_sh1 = Path(self._tmp.name) / "sh1"
        release_sh1 = Path(self._tmp.name) / "release-sh1"
        order_log = Path(self._tmp.name) / "order.log"
        queue_dir = self.root / "queue"
        sh1 = _popen_cli(
            "run", "--root", str(self.root), "--mode", "shared", "--cap", "6", "--poll", "0.05", "--",
            sys.executable, "-c",
            f"import pathlib, time; pathlib.Path({str(m_sh1)!r}).write_text('1'); "
            f"deadline = time.monotonic() + 20.0\n"
            f"while not pathlib.Path({str(release_sh1)!r}).exists() and time.monotonic() < deadline: time.sleep(0.02)\n"
            f"open({str(order_log)!r}, 'a').write('sh1-done\\n')",
        )
        ex = sh2 = None
        try:
            deadline = time.monotonic() + 15.0
            while not m_sh1.exists() and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(m_sh1.exists())

            ex = _popen_cli(
                "run", "--root", str(self.root), "--mode", "exclusive", "--poll", "0.05", "--",
                sys.executable, "-c",
                f"open({str(order_log)!r}, 'a').write('ex-start\\n'); import time; time.sleep(0.2); "
                f"open({str(order_log)!r}, 'a').write('ex-done\\n')",
            )
            # Wait deterministically until exclusive has published its FIFO ticket
            # before spawning sh2 (avoids startup races on loaded CI runners).
            deadline = time.monotonic() + 15.0
            while not list(queue_dir.glob("*.ex")) and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(list(queue_dir.glob("*.ex")), "exclusive ticket never appeared in queue/")

            sh2 = _popen_cli(
                "run", "--root", str(self.root), "--mode", "shared", "--cap", "6", "--poll", "0.05", "--",
                sys.executable, "-c",
                f"open({str(order_log)!r}, 'a').write('sh2-start\\n')",
            )
            deadline = time.monotonic() + 15.0
            while not list(queue_dir.glob("*.sh")) and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(list(queue_dir.glob("*.sh")), "sh2 ticket never appeared behind exclusive")

            release_sh1.write_text("go")
            for p in (sh1, ex, sh2):
                _, err = p.communicate(timeout=20)
                self.assertEqual(p.returncode, 0, err)
            lines = order_log.read_text().splitlines()
            self.assertEqual(lines, ["sh1-done", "ex-start", "ex-done", "sh2-start"])
        finally:
            release_sh1.write_text("go")
            for p in (sh1, ex, sh2):
                if p is not None:
                    _close_proc(p)

    def test_legacy_boot_lock_live_pid_blocks_readonly_dead_pid_does_not(self) -> None:
        legacy = Path(self._tmp.name) / "legacy-ns-boot-lock"
        legacy.mkdir()
        foreign = subprocess.Popen(["sleep", "30"])
        try:
            # Live foreign PID with mode=exclusive blocks read-only.
            (legacy / "owner").write_text(
                f"pid={foreign.pid}\nmode=exclusive\npurpose=pre-pr-run\n"
            )
            blocked = _run_cli(
                "run", "--root", str(self.root), "--mode", "shared", "--cap", "6",
                "--legacy-boot-root", str(legacy), "--wait", "0.25", "--poll", "0.05",
                "--refuse-rc", "3", "--", "true",
            )
            self.assertEqual(blocked.returncode, 3)
            self.assertTrue((legacy / "owner").exists())

            # Hand-rolled owner file without mode=exclusive must NOT block.
            (legacy / "owner").write_text(f"pid={foreign.pid}\npurpose=hand-rolled\n")
            hand_rolled = _run_cli(
                "run", "--root", str(self.root), "--mode", "shared", "--cap", "6",
                "--legacy-boot-root", str(legacy), "--wait", "1", "--poll", "0.05", "--", "true",
            )
            self.assertEqual(hand_rolled.returncode, 0, hand_rolled.stderr)

            # Ancestor PID (our own PID) must NOT block.
            (legacy / "owner").write_text(
                f"pid={os.getpid()}\nmode=exclusive\npurpose=parent\n"
            )
            ancestor = _run_cli(
                "run", "--root", str(self.root), "--mode", "shared", "--cap", "6",
                "--legacy-boot-root", str(legacy), "--wait", "1", "--poll", "0.05", "--", "true",
            )
            self.assertEqual(ancestor.returncode, 0, ancestor.stderr)
        finally:
            _close_proc(foreign)

        # Dead PID in legacy owner must NOT block and must NOT delete legacy dir.
        (legacy / "owner").write_text("pid=99999999\nmode=exclusive\npurpose=dead\n")
        ok = _run_cli(
            "run", "--root", str(self.root), "--mode", "shared", "--cap", "6",
            "--legacy-boot-root", str(legacy), "--wait", "1", "--poll", "0.05", "--", "true",
        )
        self.assertEqual(ok.returncode, 0, ok.stderr)
        self.assertTrue((legacy / "owner").exists())

    def test_admission_inheritance_rules(self) -> None:
        # exclusive under shared is refused (exit 2)
        res = _run_cli(
            "run", "--root", str(self.root), "--mode", "exclusive",
            "--admit-env", "NS_BOOT_ADMITTED", "--", "true",
            env={"NS_BOOT_ADMITTED": "shared"},
        )
        self.assertEqual(res.returncode, 2)
        # shared under shared passes straight through
        res2 = _run_cli(
            "run", "--root", str(self.root), "--mode", "shared",
            "--admit-env", "NS_BOOT_ADMITTED", "--", "true",
            env={"NS_BOOT_ADMITTED": "shared"},
        )
        self.assertEqual(res2.returncode, 0)
        # shared under exclusive passes straight through
        res3 = _run_cli(
            "run", "--root", str(self.root), "--mode", "shared",
            "--admit-env", "NS_BOOT_ADMITTED", "--", "true",
            env={"NS_BOOT_ADMITTED": "exclusive"},
        )
        self.assertEqual(res3.returncode, 0)

    def test_sigterm_forwarded_to_child_and_waits_for_exit(self) -> None:
        ready = Path(self._tmp.name) / "child-ready"
        drained = Path(self._tmp.name) / "child-drained"
        script = (
            "import pathlib, signal, sys, time\n"
            f"def h(*_): time.sleep(0.2); pathlib.Path({str(drained)!r}).write_text('yes'); sys.exit(0)\n"
            "signal.signal(signal.SIGTERM, h)\n"
            f"pathlib.Path({str(ready)!r}).write_text('1')\n"
            "while True: time.sleep(0.05)\n"
        )
        p = _popen_cli(
            "run", "--root", str(self.root), "--mode", "shared", "--cap", "6", "--",
            sys.executable, "-c", script,
        )
        try:
            deadline = time.monotonic() + 5.0
            while not ready.exists() and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(ready.exists())
            p.send_signal(signal.SIGTERM)
            _, err = p.communicate(timeout=5)
            self.assertEqual(p.returncode, 0, err)
            self.assertTrue(drained.exists())
        finally:
            _close_proc(p)

    def test_unlocked_stale_holder_file_cannot_bypass_ancestor_check(self) -> None:
        # Simulate PID reuse: a leftover unlocked holders/<our_pid> file on disk
        # (from a SIGKILLed prior process whose PID was recycled to an ancestor)
        # must NOT pass ancestor-mode or bypass lock acquisition.
        ok = _run_cli(
            "run", "--root", str(self.root), "--mode", "shared", "--cap", "6", "--", "true",
        )
        self.assertEqual(ok.returncode, 0, ok.stderr)
        stale = self.root / "holders" / str(os.getpid())
        stale.write_text(f"pid={os.getpid()}\nmode=exclusive\npurpose=reused-pid\n")
        anc = _run_cli("ancestor-mode", "--root", str(self.root))
        self.assertEqual(anc.returncode, 0)
        self.assertEqual(anc.stdout.strip(), "")
        # Even with --admit-env NS_BOOT_ADMITTED, an unlocked stale file must NOT
        # trigger passthrough; it must acquire a real slot instead.
        res = _run_cli(
            "run", "--root", str(self.root), "--mode", "shared", "--cap", "6",
            "--admit-env", "NS_BOOT_ADMITTED", "--", "true",
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("shared slot 0 of 6 acquired", res.stderr)
        self.assertNotIn("command directly", res.stderr)


if __name__ == "__main__":
    unittest.main()
