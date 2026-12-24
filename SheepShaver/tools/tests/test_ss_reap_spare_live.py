#!/usr/bin/env python3
"""Spare-live guard for `ss-reap.sh --all`.

2026-08 incident: someone ran `ss-reap.sh --all` to tidy up and it SIGTERM/SIGKILL'd
another agent's in-flight boot, because `--all` used to mark EVERY leased slot stale
and kill its emulator. A running gate is a live emulator; --all must never kill one.

These tests are fully HERMETIC — they NEVER run against the real /tmp/ss-slots and
NEVER kill a real emulator. Each builds a throwaway slots root, a tiny compiled
executable literally named `SheepShaver` (so `ps -o comm=` reports "SheepShaver" and
the reaper's PID-identity check treats it as a real emulator), and controllable dead
PIDs. The key discriminating test runs ONE `--all` over a live slot and a finished
slot together and asserts it spares the first and reaps the second.
"""

import os
import shutil
import signal
import subprocess
import tempfile
import time
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
REAPER = TOOLS / "core/ss-reap.sh"
DEAD_PID = "99999999"          # kill -0 fails -> treated as dead (as in test_slot_locking)


CC = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")


def _build_fake_emu(workdir: Path, name: str = "SheepShaver") -> Path:
    """Compile a genuine executable literally named `name`.

    The reaper's PID-identity check is `ps -p PID -o comm= == *<name>*`, and `comm`
    is the executable's own name at exec time -- NOT argv[0] (so `exec -a` won't do)
    and NOT a script's shebang interpreter (so a shell/python script reports
    bash/Python). On macOS a COPIED system binary is SIP-killed on exec and a copied
    python re-execs the framework Python, so neither reports the wanted comm. A tiny
    compiled C stub does, faithfully. A C toolchain is always present where these
    tests run -- building the emulator itself requires one.
    """
    src = workdir / "fake_emu.c"
    src.write_text(
        "#include <unistd.h>\n"
        "int main(int argc, char **argv){if(argc > 1)return 0;for(;;)pause();return 0;}\n"
    )
    exe = workdir / name
    subprocess.run([CC, "-o", str(exe), str(src)], check=True,
                   capture_output=True, text=True, timeout=120)
    return exe


def _spawn_fake_emu(workdir: Path, name: str = "SheepShaver") -> subprocess.Popen:
    """A live process whose `comm` is `name`, so pid_is_emu() matches it."""
    return subprocess.Popen([str(_build_fake_emu(workdir, name))])


def _spawn_fake_sheepshaver(workdir: Path) -> subprocess.Popen:
    return _spawn_fake_emu(workdir, "SheepShaver")


def _spawn_zombie_emu(workdir: Path) -> subprocess.Popen:
    """Return an exited, deliberately unreaped SheepShaver child."""
    child = subprocess.Popen([str(_build_fake_emu(workdir)), "exit"])
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        state = subprocess.run(
            ["ps", "-p", str(child.pid), "-o", "state="],
            text=True, capture_output=True, check=False, timeout=60,
        ).stdout.strip()
        if state.startswith("Z"):
            return child
        time.sleep(0.01)
    child.wait(timeout=5)
    raise AssertionError("fake emulator did not become a zombie")


def _make_slot(root: Path, n: int, *, wrapper_pid: str, emu_pid: str,
               label: str = "test", binary: str = "") -> Path:
    """A leased slot: a lock dir (with lock-local wrapper_pid) and a lease file.

    `binary` mirrors ss-slot-boot.sh's `binary=$BINARY` lease line; the reaper
    derives the expected emulator name from its basename.
    """
    slot = root / f"slot{n}"
    lock = slot / "lock"
    runs = slot / "runs" / "20260822-000000.1"
    runs.mkdir(parents=True)
    lock.mkdir(parents=True)
    (lock / "wrapper_pid").write_text(f"{wrapper_pid}\n", encoding="utf-8")
    lease = (f"wrapper_pid={wrapper_pid}\nemu_pid={emu_pid}\nlabel={label}\n"
             f"start=1\n")
    if binary:
        lease += f"binary={binary}\n"
    (slot / "lease").write_text(lease, encoding="utf-8")
    (runs / "system.dsk").write_bytes(b"x" * 16)     # a per-run disk copy to reclaim
    return slot


def _run_reaper(root: Path, *args: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [str(REAPER), *args], text=True, capture_output=True,
        env={**os.environ, "NS_SLOTS_ROOT": str(root)}, check=True, timeout=120)


class StaleLeasePidReuseCase(unittest.TestCase):
    """#2246: a stale lease's emu_pid reused by a LATER process of the same name.

    Leases persist, so a crashed wrapper's lease can outlive its emulator long enough for
    the pid to be reused, possibly by another SheepShaver (an e2e run, another agent's
    boot). The name check alone would let the default reaper SIGTERM it. A reused pid is
    always YOUNGER than the lease, so ss-slot-boot.sh records the emulator's own start
    (`emu_start=`) and the reaper requires the process's age to match it. Not named
    SheepShaver on purpose: such a process stalls other agents' host-exclusive launches.
    """

    def stale_slot(self, root, emu, emu_start):  # returns the slot dir
        slot = _make_slot(root / "slots", 0, wrapper_pid=DEAD_PID, emu_pid=str(emu.pid),
                          binary="/x/fake-reap-emu")
        if emu_start is not None:
            with open(slot / "lease", "a") as f:
                f.write(f"emu_start={emu_start}\n")
        return slot

    @unittest.skipUnless(CC, "no C compiler to build the fake emulator")
    def test_a_younger_process_on_a_stale_lease_is_never_killed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            emu = _spawn_fake_emu(root, "fake-reap-emu")
            self.addCleanup(lambda: (emu.kill(), emu.wait(timeout=30)))
            slot = self.stale_slot(root, emu, int(time.time()) - 3600)   # its emulator: an hour ago
            out = _run_reaper(root / "slots").stdout
            self.assertIn("NOT fake-reap-emu (PID reuse)", out)
            self.assertIn("started after this lease's emulator", out)
            self.assertIsNone(emu.poll(), "the reaper killed a process that reused the pid")
            # Same name, so it could be a real orphan behind a clock step: its disks stay.
            self.assertIn("disk copies KEPT", out)
            self.assertTrue((slot / "runs" / "20260822-000000.1" / "system.dsk").exists())
            self.assertIn("PID REUSE", _run_reaper(root / "slots", "--list").stdout)

    @unittest.skipUnless(CC, "no C compiler to build the fake emulator")
    def test_an_orphan_older_than_its_recorded_start_is_still_reaped(self):
        # A clock step (or a stalled wrapper) can make the real orphan look OLDER than
        # emu_start; that is never reuse, so it must still be killed, not leaked.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            emu = _spawn_fake_emu(root, "fake-reap-emu")
            self.addCleanup(lambda: (emu.poll() is None and emu.kill(), emu.wait(timeout=30)))
            self.stale_slot(root, emu, int(time.time()) + 60)
            self.assertIn("killing fake-reap-emu", _run_reaper(root / "slots").stdout)
            emu.wait(timeout=30)

    def test_a_real_slot_boot_records_emu_start(self):
        # Writer side: without emu_start every reader falls back to the name check.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            stub = root / "stubemu"
            stub.write_text("#!/bin/sh\necho 'PowerPC CPU emulator by stub'\n")
            stub.chmod(0o755)
            prefs = root / "p.prefs"
            prefs.write_text("rom /dev/null\n")
            env = {**os.environ, "NS_SLOTS_ROOT": str(root / "slots"),
                   "NS_HOST_EXCLUSIVE_ROOT": str(root / "hx"), "NS_HOST_EXCLUSIVE_TOKEN": ""}
            subprocess.run([str(TOOLS / "core/ss-slot-boot.sh"), "--binary", str(stub), "--prefs",
                            str(prefs), "--timeout", "15", "--label", "emu-start"],
                           env=env, capture_output=True, text=True, timeout=120)
            fields = dict(line.split("=", 1) for line in
                          (root / "slots" / "slot0" / "lease").read_text().splitlines() if "=" in line)
            self.assertRegex(fields.get("emu_start", ""), r"^\d+$")
            self.assertLessEqual(abs(int(fields["emu_start"]) - int(fields["start"])), 60)

    @unittest.skipUnless(CC, "no C compiler to build the fake emulator")
    def test_positive_control_the_leases_own_orphan_is_still_reaped(self):
        # emu_start matches the process: it IS the orphan, and must still be killed.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            emu = _spawn_fake_emu(root, "fake-reap-emu")
            self.addCleanup(lambda: (emu.poll() is None and emu.kill(), emu.wait(timeout=30)))
            self.stale_slot(root, emu, int(time.time()))
            self.assertIn("killing fake-reap-emu", _run_reaper(root / "slots").stdout)
            emu.wait(timeout=30)

    @unittest.skipUnless(CC, "no C compiler to build the fake emulator")
    def test_a_lease_without_emu_start_keeps_the_name_check(self):
        # Leases written before #2246: behaviour unchanged (name match is enough).
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            emu = _spawn_fake_emu(root, "fake-reap-emu")
            self.addCleanup(lambda: (emu.poll() is None and emu.kill(), emu.wait(timeout=30)))
            self.stale_slot(root, emu, None)
            self.assertIn("killing fake-reap-emu", _run_reaper(root / "slots").stdout)
            emu.wait(timeout=30)


class SpareLiveGuardCase(unittest.TestCase):
    @unittest.skipUnless(CC, "no C compiler to build the fake SheepShaver")
    def test_zombie_is_reapable_in_default_and_all_modes(self):
        """`kill -0` succeeds for zombies, but neither mode may call one live."""
        for args in ((), ("--all",)):
            with self.subTest(args=args), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp) / "slots"
                zombie = _spawn_zombie_emu(Path(tmp))
                try:
                    slot0 = _make_slot(
                        root, 0, wrapper_pid=str(zombie.pid), emu_pid=str(zombie.pid),
                    )
                    result = _run_reaper(root, *args)
                    self.assertIn("STALE", result.stdout, result.stdout)
                    self.assertIn("already dead", result.stdout, result.stdout)
                    self.assertFalse((slot0 / "lock").exists(), result.stdout)
                finally:
                    zombie.wait(timeout=5)

    @unittest.skipUnless(CC, "no C compiler to build the fake SheepShaver")
    def test_all_spares_live_emulator_even_when_wrapper_exited(self):
        """The exact incident shape: wrapper gone, emulator still up. --all must
        leave it running, not kill it."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            emu = _spawn_fake_sheepshaver(Path(tmp))
            try:
                slot0 = _make_slot(root, 0, wrapper_pid=DEAD_PID, emu_pid=str(emu.pid))
                result = _run_reaper(root, "--all")
                self.assertIn("spare-live guard", result.stdout, result.stdout)
                self.assertIn("LIVE run left alone", result.stdout)
                # Not reaped: the lock survives and the emulator is still alive.
                self.assertTrue((slot0 / "lock").is_dir(), "live slot was released")
                self.assertIsNone(emu.poll(), "the live emulator was killed by --all")
            finally:
                emu.send_signal(signal.SIGKILL)
                emu.wait(timeout=5)

    def test_all_spares_live_wrapper(self):
        """A live wrapper (even with no emulator) is a running gate -> spared."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            # lock owner is dead so the lock-owner shortcut does NOT fire; the LEASE
            # wrapper is this live test process, so the --all guard itself spares it.
            slot0 = _make_slot(root, 0, wrapper_pid=str(os.getpid()), emu_pid=DEAD_PID)
            (slot0 / "lock" / "wrapper_pid").write_text(f"{DEAD_PID}\n")
            result = _run_reaper(root, "--all")
            self.assertIn("LIVE run left alone", result.stdout, result.stdout)
            self.assertTrue((slot0 / "lock").is_dir())

    def test_all_still_reaps_a_finished_slot(self):
        """Positive control: --all must still release a slot with no live process."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            slot0 = _make_slot(root, 0, wrapper_pid=DEAD_PID, emu_pid=DEAD_PID)
            result = _run_reaper(root, "--all")
            self.assertIn("released", result.stdout, result.stdout)
            self.assertFalse((slot0 / "lock").is_dir(), "finished slot not released")
            # The per-run disk copy is reclaimed; logs would be kept.
            self.assertFalse(list((slot0 / "runs").rglob("system.dsk")))

    @unittest.skipUnless(CC, "no C compiler to build the fake SheepShaver")
    def test_all_is_discriminating_spare_live_and_reap_dead_in_one_run(self):
        """THE contract: one `--all` invocation spares the live gate AND reaps the
        finished one. Proves the guard is selective, not a blanket no-op."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            emu = _spawn_fake_sheepshaver(Path(tmp))
            try:
                live = _make_slot(root, 0, wrapper_pid=DEAD_PID, emu_pid=str(emu.pid),
                                  label="live-gate")
                dead = _make_slot(root, 1, wrapper_pid=DEAD_PID, emu_pid=DEAD_PID,
                                  label="finished")
                result = _run_reaper(root, "--all")
                self.assertTrue((live / "lock").is_dir(), "live slot0 was reaped")
                self.assertIsNone(emu.poll(), "live emulator was killed")
                self.assertFalse((dead / "lock").is_dir(), "finished slot1 not reaped")
                self.assertIn("LIVE run left alone", result.stdout)
                self.assertIn("released", result.stdout)
            finally:
                emu.send_signal(signal.SIGKILL)
                emu.wait(timeout=5)

    @unittest.skipUnless(CC, "no C compiler to build the fake SheepShaver")
    def test_all_dry_run_never_kills_a_live_emulator(self):
        """--dry-run --all must report intent only and touch nothing that's live."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            emu = _spawn_fake_sheepshaver(Path(tmp))
            try:
                slot0 = _make_slot(root, 0, wrapper_pid=DEAD_PID, emu_pid=str(emu.pid))
                result = _run_reaper(root, "--all", "--dry-run")
                self.assertIn("LIVE run left alone", result.stdout)
                self.assertTrue((slot0 / "lock").is_dir())
                self.assertIsNone(emu.poll())
            finally:
                emu.send_signal(signal.SIGKILL)
                emu.wait(timeout=5)

    @unittest.skipUnless(CC, "no C compiler to build the fake emulator")
    def test_all_spares_live_emulator_under_a_renamed_binary(self):
        """A fork rename / custom --binary: the guard derives the expected name from
        the lease's `binary=`, so a live emulator named NOT-"SheepShaver" is still
        recognised and spared. Without this the guard would be a silent no-op and
        --all would delete the live disk."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            emu = _spawn_fake_emu(Path(tmp), "MyForkEmu")
            try:
                exe = Path(tmp) / "MyForkEmu"
                slot0 = _make_slot(root, 0, wrapper_pid=DEAD_PID,
                                   emu_pid=str(emu.pid), binary=str(exe))
                result = _run_reaper(root, "--all")
                self.assertIn("LIVE run left alone", result.stdout, result.stdout)
                self.assertIn("name=MyForkEmu", result.stdout)
                self.assertTrue((slot0 / "lock").is_dir(), "renamed live emu was reaped")
                self.assertIsNone(emu.poll(), "renamed live emulator was killed")
            finally:
                emu.send_signal(signal.SIGKILL)
                emu.wait(timeout=5)

    @unittest.skipUnless(CC, "no C compiler to build the fake emulator")
    def test_all_reaps_when_pid_is_a_different_binary_than_the_lease(self):
        """PID reuse: the recorded emu_pid is alive but is NOT the lease's binary, so
        it is not our emulator -> the slot is force-reaped and the impostor is NOT
        killed (the reaper won't signal a PID that isn't the recorded binary)."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            impostor = _spawn_fake_emu(Path(tmp), "SomethingElse")
            try:
                slot0 = _make_slot(root, 0, wrapper_pid=DEAD_PID,
                                   emu_pid=str(impostor.pid),
                                   binary=str(Path(tmp) / "MyForkEmu"))
                result = _run_reaper(root, "--all")
                self.assertFalse((slot0 / "lock").is_dir(), "impostor slot not reaped")
                self.assertIn("NOT MyForkEmu (PID reuse)", result.stdout)
                self.assertIsNone(impostor.poll(), "reaper killed an unrelated PID")
            finally:
                impostor.send_signal(signal.SIGKILL)
                impostor.wait(timeout=5)


class ListCensusCase(unittest.TestCase):
    """`ss-reap.sh --list` (#1349): enumerate live runs and their owners.

    The defect it closes: a stale ss-visual-capture.py wrapper sat resident for
    7h36m with its emulator long gone, and the only way to identify one was to
    hand-walk /tmp/ss-slots/*/lease and `ps` each wrapper_pid. Nothing enumerated
    runs, so a cold agent on a shared host could not tell what was running, let
    alone whether it was theirs -- and correctly left it alone.

    These tests are hermetic in the same way as the spare-live ones above: a
    throwaway slots root, compiled fake emulators, and PIDs the test owns. The
    load-bearing assertion in every one of them is that --list KILLED NOTHING.
    """

    @staticmethod
    def _spawn_live_wrapper() -> subprocess.Popen:
        """Any live process will do as a stand-in wrapper: --list reads, never signals."""
        return subprocess.Popen(["sleep", "60"])

    @unittest.skipUnless(CC, "no C compiler to build the fake SheepShaver")
    def test_list_reports_a_live_run_and_touches_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            emu = _spawn_fake_sheepshaver(Path(tmp))
            wrapper = self._spawn_live_wrapper()
            try:
                slot0 = _make_slot(root, 0, wrapper_pid=str(wrapper.pid),
                                   emu_pid=str(emu.pid), label="live-run")
                result = _run_reaper(root, "--list")
                self.assertIn("slot0  LIVE", result.stdout)
                self.assertIn("label=live-run", result.stdout)
                self.assertIsNone(emu.poll(), "--list killed the emulator")
                self.assertIsNone(wrapper.poll(), "--list killed the wrapper")
                self.assertTrue((slot0 / "lock").is_dir(), "--list released a lock")
                self.assertTrue((slot0 / "runs" / "20260822-000000.1" / "system.dsk").exists(),
                                "--list deleted a run's disk copy")
            finally:
                for proc in (emu, wrapper):
                    proc.send_signal(signal.SIGKILL)
                    proc.wait(timeout=5)

    @unittest.skipUnless(CC, "no C compiler to build the fake SheepShaver")
    def test_list_names_a_wrapper_that_outlived_its_emulator(self):
        """The exact #1349 shape, and the case the reaper deliberately cannot clear."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            _build_fake_emu(Path(tmp))          # so the lease's binary= resolves
            wrapper = self._spawn_live_wrapper()
            try:
                _make_slot(root, 3, wrapper_pid=str(wrapper.pid), emu_pid=DEAD_PID,
                           label="orphan-wrapper",
                           binary=str(Path(tmp) / "SheepShaver"))
                result = _run_reaper(root, "--list")
                self.assertIn("slot3  ORPHAN-WRAPPER", result.stdout)
                self.assertIn("OUTLIVED its emulator", result.stdout)
                # The remedy names the EXACT pid, because "kill by name" is the
                # one thing this protocol forbids outright.
                self.assertIn(f"kill {wrapper.pid}", result.stdout)
                self.assertIsNone(wrapper.poll(), "--list killed the wrapper")
            finally:
                wrapper.send_signal(signal.SIGKILL)
                wrapper.wait(timeout=5)

    @unittest.skipUnless(CC, "no C compiler to build the fake SheepShaver")
    def test_list_distinguishes_orphan_emu_finished_and_free(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            emu = _spawn_fake_sheepshaver(Path(tmp))
            try:
                _make_slot(root, 0, wrapper_pid=DEAD_PID, emu_pid=str(emu.pid),
                           label="orphan-emu", binary=str(Path(tmp) / "SheepShaver"))
                _make_slot(root, 1, wrapper_pid=DEAD_PID, emu_pid=DEAD_PID,
                           label="finished")
                result = _run_reaper(root, "--list")
                self.assertIn("slot0  ORPHAN-EMU", result.stdout)
                self.assertIn("slot1  FINISHED", result.stdout)
                self.assertIn("slot2  FREE", result.stdout)
                self.assertIsNone(emu.poll(), "--list killed the orphan emulator")
                self.assertTrue((root / "slot0" / "lock").is_dir(),
                                "--list released an orphan-emu lock")
            finally:
                emu.send_signal(signal.SIGKILL)
                emu.wait(timeout=5)

    def test_list_refuses_to_be_combined_with_a_reaping_flag(self):
        """Its output must never be readable as "what --all would do"."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            (root / "slot0").mkdir(parents=True)
            for flag in ("--all", "--dry-run"):
                with self.subTest(flag=flag):
                    result = subprocess.run(
                        [str(REAPER), "--list", flag], text=True, capture_output=True,
                        env={**os.environ, "NS_SLOTS_ROOT": str(root)}, check=False, timeout=120)
                    self.assertEqual(result.returncode, 2, result.stdout)
                    self.assertIn("read-only", result.stderr)


if __name__ == "__main__":
    unittest.main()
