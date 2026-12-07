"""ns-host-lease: front-door classes and the measurement gate-hold (Ken's decisions, 2026-11-08)."""
import fcntl
import os
import re
import select
import shlex
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOOL = HERE / "ns-host-lease"
GATES = HERE.parents[1] / "tools" / "gates.sh"

# Matches test_ns_boot_lock.ADMIT_S (#3597) for eventual-admission tests after
# dead-lease reclaim on loaded CI runners; refusal tests keep short --wait bounds.
ADMIT_S = 120


def _read_line_bounded(stream, timeout_s: float = 60.0) -> str:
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
        # Read 1 byte at a time so neither TextIOWrapper nor an oversized os.read
        # consumes bytes past the newline before any later pipe read/communicate.
        chunk = os.read(fd, 1)
        if not chunk:
            break
        buf.extend(chunk)
        if chunk == b"\n":
            break
    return bytes(buf).decode(errors="replace")


def kv(path: Path) -> dict:
    try:
        return dict(line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)
    except OSError:
        return {}


# Expiry publication and receipt append are separate production operations.
# Require a complete existing-format line as well as expired state; seeing the
# marker alone neither commits receipt bytes nor proves their write succeeded.
_EXCEEDED_LINE = re.compile(
    r"\[MEASUREMENT-GATE-HOLD\] EXCEEDED ts=\d+ cap_s=\d+ owner_pid=\d+ "
    r"purpose=[^\n]*; gate runs resumed, later work in this measurement is NOT protected from gates\n")


def wait_for_expiry_and_receipt(marker, receipts, deadline, *, clock=time):
    """Observe both effects before the caller's unchanged absolute deadline."""
    while clock.monotonic() < deadline:
        state = kv(marker).get("state")
        try:
            payload = receipts.read_text()
        except FileNotFoundError:
            payload = ""
        complete = any(_EXCEEDED_LINE.fullmatch(line) is not None
                       for line in payload.splitlines(keepends=True))
        if state == "expired" and complete:
            # Reads/IO can themselves consume the remainder. Never earn a late
            # success merely because both files became valid at the deadline.
            return clock.monotonic() < deadline
        remaining = deadline - clock.monotonic()
        if remaining <= 0:
            break
        clock.sleep(min(0.2, remaining))
    return False


class GateHoldReceiptObservation(unittest.TestCase):
    """Deterministic file/publication controls; no processes or wall sleeps."""
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.marker = Path(self.tmp.name) / "measurement"
        self.receipts = Path(self.tmp.name) / "receipts"
        self.line = ("[MEASUREMENT-GATE-HOLD] EXCEEDED ts=1 cap_s=2 owner_pid=123 "
                     "purpose=fixture; gate runs resumed, later work in this measurement "
                     "is NOT protected from gates\n")

    def clock(self, update=lambda *_: None):
        class Clock:
            now = 0.0
            sleeps = 0
            def monotonic(inner):
                return inner.now
            def sleep(inner, seconds):
                if seconds <= 0:
                    raise AssertionError("observer attempted an unbounded/negative sleep")
                inner.now += seconds
                inner.sleeps += 1
                update(inner)
        return Clock()

    def test_expired_before_receipt_waits_for_complete_append(self):
        self.marker.write_text("state=expired\n")
        def update(clock):
            self.receipts.write_text(self.line if clock.sleeps == 3 else self.line[:-1])
        clock = self.clock(update)
        self.assertTrue(wait_for_expiry_and_receipt(self.marker, self.receipts, 15, clock=clock))
        self.assertEqual(clock.sleeps, 3)
        self.assertLess(clock.now, 15)

    def test_missing_or_partial_receipt_never_passes_at_deadline(self):
        self.marker.write_text("state=expired\n")
        for payload in (None, "", "[MEASUREMENT-GATE-HOLD] EXCEEDED\n", self.line[:-1]):
            with self.subTest(payload=payload):
                self.receipts.unlink(missing_ok=True)
                if payload is not None:
                    self.receipts.write_text(payload)
                clock = self.clock()
                self.assertFalse(wait_for_expiry_and_receipt(self.marker, self.receipts, 15, clock=clock))
                self.assertEqual(clock.now, 15)

    def test_receipt_without_expired_state_never_passes(self):
        self.marker.write_text("state=held\n")
        self.receipts.write_text(self.line)
        clock = self.clock()
        self.assertFalse(wait_for_expiry_and_receipt(self.marker, self.receipts, 15, clock=clock))
        self.assertEqual(clock.now, 15)

    def test_receipt_read_cannot_finish_at_or_after_deadline(self):
        self.marker.write_text("state=expired\n")
        for completed_at in (15.0, 15.1):
            with self.subTest(completed_at=completed_at):
                clock = self.clock()
                clock.now = 14.9
                payload = self.line
                class ReadOverrun:
                    def read_text(inner):
                        clock.now = completed_at
                        return payload
                self.assertFalse(wait_for_expiry_and_receipt(
                    self.marker, ReadOverrun(), 15, clock=clock))
                self.assertEqual(clock.sleeps, 0)
                self.assertEqual(clock.now, completed_at)

    def test_joint_publication_at_deadline_is_not_late_success(self):
        self.marker.write_text("state=held\n")
        self.receipts.write_text(self.line)
        def update(clock):
            if clock.now >= 15:
                self.marker.write_text("state=expired\n")
        clock = self.clock(update)
        self.assertFalse(wait_for_expiry_and_receipt(self.marker, self.receipts, 15, clock=clock))
        self.assertEqual(clock.now, 15)
        self.assertEqual(kv(self.marker).get("state"), "expired")


class GateHold(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.root = Path(self.tmp.name) / "gates"
        self.root.mkdir()
        self.receipts = Path(self.tmp.name) / "receipts"
        self.env = {**os.environ, "NS_GATES_LOCK_ROOT": str(self.root),
                    "NS_MEASUREMENT_RECEIPTS": str(self.receipts)}
        self.procs = []

    def tearDown(self):
        for p in self.procs:
            if p.poll() is None:
                p.kill()
            p.wait(timeout=30)
        holder = kv(self.root / "measurement").get("pid")
        if holder and holder.isdigit():
            try:
                os.kill(int(holder), 15)
            except ProcessLookupError:
                pass
            # Let the holder finish removing its marker before the directory goes away.
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                try:
                    os.kill(int(holder), 0)
                except ProcessLookupError:
                    break
                time.sleep(0.05)
        self.tmp.cleanup()

    def owner(self, seconds=60):
        p = subprocess.Popen([sys.executable, "-c", f"import time; time.sleep({seconds})"])
        self.procs.append(p)
        return p

    def lock_holder(self, how, seconds):
        """A running gate run: LOCK_SH (shared tier) or LOCK_EX (exclusive / older gates.sh)."""
        code = ("import fcntl,os,sys,time; fd=os.open(sys.argv[1], os.O_RDWR|os.O_CREAT, 0o666); "
                f"fcntl.flock(fd, fcntl.{how}); print('held', flush=True); time.sleep(float(sys.argv[2]))")
        p = subprocess.Popen([sys.executable, "-c", code, str(self.root / "lock"), str(seconds)],
                             text=True, stdout=subprocess.PIPE)
        self.procs.append(p)
        self.assertEqual(_read_line_bounded(p.stdout, 60.0).strip(), "held")
        return p

    def hold(self, owner, *extra, timeout=60):
        return subprocess.run([str(TOOL), "gate-hold", "--owner-pid", str(owner.pid),
                               "--purpose", "unit measurement", *extra],
                              env=self.env, text=True, capture_output=True, timeout=timeout)

    def gate_acquire(self, tier="tools", wait="3"):
        script = ('source "$1"; TIER="$2"; REASON=r; gates_host_lock_acquire; rc=$?; echo "rc=$rc"; '
                  'gates_host_lock_release')
        return subprocess.run(["bash", "-c", script, "f", str(GATES), tier],
                              env={**self.env, "GATES_LIB_ONLY": "1", "NS_GATES_LOCK_WAIT": wait},
                              text=True, capture_output=True, timeout=60)

    def test_running_gate_runs_finish_before_the_hold_is_granted(self):
        running = self.lock_holder("LOCK_SH", 3)
        start = time.monotonic()
        r = self.hold(self.owner())
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertGreaterEqual(time.monotonic() - start, 2.0, "granted while a gate run held the lock")
        self.assertIsNotNone(running.poll())
        self.assertIn("result=DRAINED", r.stdout)
        self.assertEqual(kv(self.root / "measurement")["state"], "held")

    def test_no_new_gate_run_is_admitted_while_held(self):
        self.assertEqual(self.hold(self.owner()).returncode, 0)
        for tier in ("tools", "golden"):
            got = self.gate_acquire(tier)
            self.assertIn("rc=3", got.stdout, got.stdout + got.stderr)
            self.assertIn("MEASUREMENT gate-hold state=held", got.stdout)

    def test_draining_marker_already_stops_new_admissions(self):
        self.lock_holder("LOCK_SH", 30)
        owner = self.owner()
        holder = subprocess.Popen([str(TOOL), "gate-hold", "--owner-pid", str(owner.pid)],
                                  env=self.env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.procs.append(holder)
        deadline = time.monotonic() + 10
        while kv(self.root / "measurement").get("state") != "draining" and time.monotonic() < deadline:
            time.sleep(0.1)
        got = self.gate_acquire("task", wait="2")
        self.assertIn("rc=3", got.stdout, "a new gate run jumped a draining measurement")

    def test_cap_expiry_resumes_gates_and_records_a_receipt(self):
        self.assertEqual(self.hold(self.owner(), "--cap", "2").returncode, 0)
        deadline = time.monotonic() + 15
        self.assertTrue(wait_for_expiry_and_receipt(self.root / "measurement", self.receipts, deadline),
                        "expiry and complete receipt were not both observed within the original 15s")
        self.assertEqual(kv(self.root / "measurement").get("state"), "expired")
        self.assertIn("[MEASUREMENT-GATE-HOLD] EXCEEDED", self.receipts.read_text())
        got = self.gate_acquire("tools", wait="10")
        self.assertIn("rc=0", got.stdout, got.stdout + got.stderr)

    def test_drain_timeout_refuses_and_withdraws(self):
        self.lock_holder("LOCK_EX", 30)   # e.g. an older gates.sh mid-run
        r = self.hold(self.owner(), "--wait", "1")
        self.assertEqual(r.returncode, 3, r.stderr)
        self.assertIn("TIMEOUT", r.stdout + r.stderr)
        time.sleep(0.5)
        self.assertFalse((self.root / "measurement").exists())

    # ---- #3021: the gate root is untrusted input ----------------------------------------------
    def victim(self, name):
        path = Path(self.tmp.name) / "home" / name
        path.parent.mkdir(exist_ok=True)
        path.write_text("# victim's own file\n")
        return path

    def test_a_symlinked_gate_root_is_refused_and_its_target_untouched(self):
        target = Path(self.tmp.name) / "home" / "private-dir"
        target.mkdir(parents=True)
        target.chmod(0o700)
        self.root.rmdir()
        self.root.symlink_to(target)
        r = self.hold(self.owner())
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertIn("refusing the gate lock root", r.stderr)
        self.assertEqual(list(target.iterdir()), [])
        self.assertEqual(target.stat().st_mode & 0o7777, 0o700)

    def test_an_unsafe_ancestor_cannot_redirect_gate_writes(self):
        home = Path(self.tmp.name) / "private"
        target = home / "gates"
        target.mkdir(parents=True, mode=0o700)
        marker = target / "measurement"
        marker.write_text("private contents\n")
        writable = Path(self.tmp.name) / "writable"
        writable.mkdir()
        (writable / "alias").symlink_to(home, target_is_directory=True)
        self.env["NS_GATES_LOCK_ROOT"] = str(writable / "alias" / "gates")
        owner = self.owner()
        for mode in (0o777, 0o775):
            with self.subTest(mode=oct(mode)):
                writable.chmod(mode)
                r = self.hold(owner)
                self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
                self.assertIn("refusing the gate lock root", r.stderr)
                self.assertEqual(marker.read_text(), "private contents\n")
                self.assertEqual(sorted(p.name for p in target.iterdir()), ["measurement"])

    def test_missing_parents_are_not_created_below_an_unsafe_ancestor(self):
        writable = Path(self.tmp.name) / "writable"
        writable.mkdir()
        writable.chmod(0o777)
        self.env["NS_GATES_LOCK_ROOT"] = str(writable / "missing" / "gates")
        r = self.hold(self.owner())
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertEqual(list(writable.iterdir()), [])

    def test_trusted_aliases_and_missing_private_parents_still_work(self):
        alias = Path(self.tmp.name) / "alias"
        alias.symlink_to(Path(self.tmp.name), target_is_directory=True)
        self.env["NS_GATES_LOCK_ROOT"] = str(alias / "new" / "gates")
        # Own the foreground holder directly so cleanup never depends on a marker
        # read through the alias under test.
        p = subprocess.Popen([str(TOOL), "gate-hold", "--owner-pid", str(os.getpid()),
                              "--foreground"], env=self.env, text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.procs.append(p)
        try:
            deadline = time.monotonic() + 10
            marker = Path(self.tmp.name) / "new" / "gates" / "measurement"
            while kv(marker).get("state") != "held" and p.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertEqual(kv(marker).get("state"), "held")
        finally:
            p.terminate()
            p.communicate(timeout=10)

    def test_parent_traversal_is_refused_before_creating_a_root(self):
        self.env["NS_GATES_LOCK_ROOT"] = str(self.root / ".." / "unwanted")
        r = self.hold(self.owner())
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertFalse((self.root.parent / "unwanted").exists())

    def test_planted_symlinks_in_the_gate_root_and_receipts_are_not_followed(self):
        history, receipts = self.victim("history"), self.victim("receipts")
        (self.root / "history.log").symlink_to(history)
        self.receipts.symlink_to(receipts)
        self.assertEqual(self.hold(self.owner(), "--cap", "1").returncode, 0)
        deadline = time.monotonic() + 15
        while kv(self.root / "measurement").get("state") != "expired" and time.monotonic() < deadline:
            time.sleep(0.2)
        self.assertEqual(kv(self.root / "measurement").get("state"), "expired")
        for victim in (history, receipts):
            self.assertEqual(victim.read_text(), "# victim's own file\n")

    def test_a_planted_lock_symlink_is_refused(self):
        lock = self.victim("lock")
        (self.root / "lock").symlink_to(lock)
        r = self.hold(self.owner(), "--wait", "2")
        self.assertNotEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(lock.read_text(), "# victim's own file\n")

    def test_owner_exit_ends_the_hold(self):
        owner = self.owner(seconds=1.5)
        self.assertEqual(self.hold(owner).returncode, 0)
        owner.wait(timeout=60)
        deadline = time.monotonic() + 10
        while (self.root / "measurement").exists() and time.monotonic() < deadline:
            time.sleep(0.2)
        self.assertFalse((self.root / "measurement").exists())
        self.assertIn("rc=0", self.gate_acquire("tools", wait="10").stdout)
        events = [kv_line.split()[0] for kv_line in (self.root / "history.log").read_text().splitlines()]
        self.assertIn("event=measure-acquire", events)
        self.assertIn("event=measure-release", events)

    def test_gates_resume_their_per_gate_measurement_wait_after_expiry(self):
        self.assertEqual(self.hold(self.owner(), "--cap", "1").returncode, 0)
        deadline = time.monotonic() + 15
        while kv(self.root / "measurement").get("state") != "expired" and time.monotonic() < deadline:
            time.sleep(0.2)
        lease = Path(self.tmp.name) / "matrix-lease"
        sleeper = self.owner()
        lease.write_text(f"pid={sleeper.pid}\nmeasurement=1\npurpose=matrix\n")
        script = 'source "$1"; TIER=task; gates_measurement_lease_wait build-ss; echo "rc=$?"'
        r = subprocess.run(["bash", "-c", script, "f", str(GATES)],
                           env={**self.env, "GATES_LIB_ONLY": "1", "NS_MEASUREMENT_LEASE": str(lease),
                                "NS_MEASUREMENT_WAIT": "2"}, text=True, capture_output=True, timeout=60)
        self.assertIn("rc=0", r.stdout, r.stdout + r.stderr)
        self.assertIn("EXPIRED at its cap", r.stdout)


class FrontDoor(unittest.TestCase):
    def test_shared_class_runs_under_a_boot_token(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            env = {**os.environ, "NS_BOOT_LOCK_ROOT": str(t / "lock"), "NS_BOOT_SHARED_ROOT": str(t / "s"),
                   "NS_HOST_EXCLUSIVE_ROOT": str(t / "hx")}
            env.pop("NS_BOOT_ADMITTED", None)
            r = subprocess.run([str(TOOL), "shared", "--purpose", "u", "--", "bash", "-c",
                                'ls "$NS_BOOT_SHARED_ROOT"; echo "$NS_BOOT_ADMITTED"'],
                               env=env, text=True, capture_output=True, timeout=30)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.split(), ["token0", "shared"])

    def test_status_lines_flag_is_forwarded_for_shared_only(self):
        # #2979: value-less flag for the app's bounded wait; exclusive refuses it.
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            env = {**os.environ, "NS_BOOT_LOCK_ROOT": str(t / "lock"), "NS_BOOT_SHARED_ROOT": str(t / "s"),
                   "NS_HOST_EXCLUSIVE_ROOT": str(t / "hx"), "NS_GATES_LOCK_ROOT": str(t / "g")}
            env.pop("NS_BOOT_ADMITTED", None)
            r = subprocess.run([str(TOOL), "shared", "--wait", "5", "--status-lines", "--", "true"],
                               env=env, text=True, capture_output=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertRegex(r.stderr, r"(?m)^\[BOOT-ADMISSION\] state=admitted waited_s=\d+$")
            plain = subprocess.run([str(TOOL), "shared", "--", "true"], env=env, text=True,
                                   capture_output=True, timeout=60)
            self.assertNotIn("[BOOT-ADMISSION]", plain.stderr)
            self.assertEqual(subprocess.run([str(TOOL), "exclusive", "--status-lines", "--", "true"],
                                            env=env, capture_output=True, timeout=60).returncode, 2)

    def test_unknown_class_and_options_are_refused(self):
        self.assertEqual(subprocess.run([str(TOOL), "loud"], capture_output=True, timeout=120).returncode, 2)
        self.assertEqual(subprocess.run([str(TOOL), "shared", "--drain-wait", "1", "--", "true"],
                                        capture_output=True, timeout=120).returncode, 2)

    def _front_door_env(self, root: Path) -> dict[str, str]:
        env = {
            **os.environ,
            "NS_BOOT_LOCK_ROOT": str(root / "lock"),
            "NS_BOOT_SHARED_ROOT": str(root / "s"),
            "NS_HOST_EXCLUSIVE_ROOT": str(root / "hx"),
            "NS_BOOT_LOCK_RECLAIMS": str(root / "reclaims"),
            "NS_GATES_LOCK_ROOT": str(root / "g"),
            "NS_BOOT_LOCK_GRACE_S": "0",
            "NS_BOOT_LOCK_POLL_S": "0.2",
        }
        env.pop("NS_BOOT_ADMITTED", None)
        return env

    def test_shared_descendant_of_host_lease_owner_is_admitted(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            env = self._front_door_env(t)
            hostx = t / "hx" / "lock"
            hostx.mkdir(parents=True)
            (hostx / "owner_pid").write_text(f"{os.getpid()}\n")
            (hostx / "token").write_text(f"{os.getpid()}-lease\n")
            inner = (f"{shlex.quote(str(TOOL))} shared --purpose 'sheep boot' --wait 0 "
                     f"--refuse-rc 76 --status-lines -- touch {shlex.quote(str(t / 'ran'))}")
            r = subprocess.run(["bash", "-c", f"bash -c {shlex.quote(inner)}"], env=env, text=True,
                               capture_output=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue((t / "ran").exists())
            self.assertIn("[BOOT-ADMISSION] state=admitted waited_s=0 via=parent", r.stderr)
            self.assertTrue(hostx.exists())

    def test_shared_foreign_host_lease_is_still_blocked(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            env = self._front_door_env(t)
            foreign = subprocess.Popen(["sleep", "300"])
            try:
                hostx = t / "hx" / "lock"
                hostx.mkdir(parents=True)
                (hostx / "owner_pid").write_text(f"{foreign.pid}\n")
                (hostx / "token").write_text(f"{foreign.pid}-lease\n")
                r = subprocess.run([str(TOOL), "shared", "--purpose", "sheep boot",
                                    "--wait", "1", "--refuse-rc", "76", "--status-lines",
                                    "--", "touch", str(t / "ran")],
                                   env=env, text=True, capture_output=True, timeout=60)
                self.assertEqual(r.returncode, 76, r.stderr)
                self.assertFalse((t / "ran").exists())
                self.assertRegex(r.stderr, r"\[BOOT-ADMISSION\] state=timeout reason=exclusive ")
            finally:
                foreign.kill()
                foreign.wait(timeout=30)

    def test_shared_dead_host_lease_reclaims_cleanly(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            env = {
                **self._front_door_env(t),
                "NS_HOST_EXCLUSIVE_PGREP_NAME": "ns-no-such-emulator-3679",
                "NS_HOST_EXCLUSIVE_PGREP_QEMU": "ns-no-such-qemu-3679",
            }
            dead = subprocess.Popen(["true"])
            dead.wait(timeout=30)
            hostx = t / "hx" / "lock"
            hostx.mkdir(parents=True)
            (hostx / "owner_pid").write_text(f"{dead.pid}\n")
            (hostx / "token").write_text(f"{dead.pid}-dead\n")
            r = subprocess.run([str(TOOL), "shared", "--purpose", "sheep boot",
                                "--wait", str(ADMIT_S), "--refuse-rc", "76", "--status-lines",
                                "--", "touch", str(t / "ran")],
                               env=env, text=True, capture_output=True, timeout=ADMIT_S + 60)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertTrue((t / "ran").exists())
            self.assertFalse(hostx.exists())
            self.assertNotIn("via=parent", r.stderr)

    def test_shared_foreign_boot_lock_blocks_over_ancestor_host_lease(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            env = self._front_door_env(t)
            hostx = t / "hx" / "lock"
            hostx.mkdir(parents=True)
            (hostx / "owner_pid").write_text(f"{os.getpid()}\n")
            (hostx / "token").write_text(f"{os.getpid()}-lease\n")
            foreign = subprocess.Popen(["sleep", "300"])
            try:
                lock = t / "lock"
                lock.mkdir()
                (lock / "owner").write_text(f"pid={foreign.pid}\npurpose=foreign\nmode=exclusive\n")
                r = subprocess.run([str(TOOL), "shared", "--purpose", "sheep boot",
                                    "--wait", "1", "--refuse-rc", "76", "--status-lines",
                                    "--", "touch", str(t / "ran")],
                                   env=env, text=True, capture_output=True, timeout=60)
                self.assertEqual(r.returncode, 76, r.stderr)
                self.assertFalse((t / "ran").exists())
                self.assertRegex(r.stderr, r"\[BOOT-ADMISSION\] state=timeout reason=exclusive ")
            finally:
                foreign.kill()
                foreign.wait(timeout=30)


if __name__ == "__main__":
    unittest.main()
