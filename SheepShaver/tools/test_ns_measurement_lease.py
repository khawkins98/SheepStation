#!/usr/bin/env python3
"""Unit tests for the scored-measurement hold (#1938 host hygiene).

WHY THESE EXIST.  On 2026-09-24 a parallel agent's builds and gates ran during a
pre-registered measurement matrix and contaminated its quiet cells; the boot lock
serialises boots, not compiles.  ns-measurement-lease.sh makes builds/gates wait while a
scored runner publishes `measurement=1`, and tools/gates.sh calls it before each gate.
These tests pin, on fixture owner files (never the real /tmp/ns-boot-lock):
  * only a LIVE `measurement=1` marker holds -- an ordinary boot hold, a dead pid, or a
    marker with no pid never blocks a build;
  * the wait is bounded and says so, and the override proceeds but is printed loudly;
  * a gate that is still held at the bound is UNMEASURED and its command never runs;
  * (#2064) a plain `make` through src/Unix/ns-measurement-lease.mk and autogen.sh wait
    the same way, before ANY target (including under -j); --quiet keeps a clear host
    silent; an override over a held lease leaves an attributable receipt.
They say nothing about whether any real build would have perturbed any real measurement.
"""
from __future__ import annotations

import os
import select
import shlex
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
HELPER = HERE / "ns-measurement-lease.sh"
UNIX = HERE.parent / "src" / "Unix"
LEASE_MK = UNIX / "ns-measurement-lease.mk"
GATES = HERE.parents[1] / "tools" / "gates.sh"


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
        # consumes subsequent lines before waiter/make .communicate() runs.
        chunk = os.read(fd, 1)
        if not chunk:
            break
        buf.extend(chunk)
        if chunk == b"\n":
            break
    return bytes(buf).decode(errors="replace")


def live_pid() -> subprocess.Popen:
    return subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])


def dead_pid() -> int:
    p = subprocess.Popen([sys.executable, "-c", "pass"])
    p.wait(timeout=30)
    return p.pid


class Fixture(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        t = Path(self.tmp.name)
        self.lock = t / "ns-boot-lock"
        self.matrix = t / "ns-measurement-lease"
        self.env = {**os.environ, "NS_BOOT_LOCK_ROOT": str(self.lock),
                    "NS_MEASUREMENT_LEASE": str(self.matrix)}
        self.receipts = t / "receipts"
        self.env["NS_MEASUREMENT_RECEIPTS"] = str(self.receipts)
        # An outer make (make test-tools-ci) must not leak its flags, restart count or
        # "already waited" marker into the fixture makes below.
        for k in ("NS_GATES_IGNORE_MEASUREMENT", "NS_MEASUREMENT_LEASE_WAITED", "MAKEFLAGS",
                  "MFLAGS", "MAKELEVEL", "MAKE_RESTARTS", "NS_MEASUREMENT_WAIT",
                  "NS_MEASUREMENT_POLL"):
            self.env.pop(k, None)
        self.procs = []

    def tearDown(self):
        for p in self.procs:
            p.kill()
            p.wait(timeout=30)
        self.tmp.cleanup()

    def holder(self) -> int:
        p = live_pid()
        self.procs.append(p)
        return p.pid

    def owner(self, text: str):
        self.lock.mkdir(exist_ok=True)
        (self.lock / "owner").write_text(text)

    def helper(self, *args, **env):
        return subprocess.run(["bash", str(HELPER), *args], env={**self.env, **env},
                              text=True, capture_output=True, timeout=30)


class Check(Fixture):
    def test_absent_is_clear(self):
        r = self.helper("check")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("CLEAR", r.stdout)

    def test_ordinary_boot_hold_does_not_block(self):
        self.owner(f"pid={self.holder()}\nstarted=x\npurpose=functional e2e boot\n")
        self.assertEqual(self.helper("check").returncode, 0)

    def test_live_measurement_marker_in_boot_lock_holds(self):
        pid = self.holder()
        self.owner(f"pid={pid}\nstarted=s\npurpose=ns-load-ab arm Q1\nmeasurement=1\n")
        r = self.helper("check")
        self.assertEqual(r.returncode, 3)
        self.assertIn(f"HELD source={self.lock}/owner pid={pid}", r.stdout)
        self.assertIn("purpose=ns-load-ab arm Q1", r.stdout)

    def test_live_matrix_lease_holds_between_arms(self):
        # No boot lock at all (the gap between arms) -- the matrix file alone holds.
        self.matrix.write_text(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix\n")
        self.assertEqual(self.helper("check").returncode, 3)

    def test_dead_or_unattributed_markers_are_ignored_and_reported(self):
        for text, why in ((f"pid={dead_pid()}\nmeasurement=1\npurpose=crashed\n", "pid-dead"),
                          ("measurement=1\npurpose=no pid\n", "no-pid")):
            with self.subTest(why=why):
                self.owner(text)
                r = self.helper("check")
                self.assertEqual(r.returncode, 0, r.stdout)
                self.assertIn(f"IGNORED source={self.lock}/owner reason={why}", r.stdout)

    def test_marker_must_be_exact(self):
        for line in ("measurement=0", "measurement=1 ", "# measurement=1", "xmeasurement=1"):
            with self.subTest(line=line):
                self.owner(f"pid={self.holder()}\n{line}\n")
                self.assertEqual(self.helper("check").returncode, 0)


class Wait(Fixture):
    def test_bounded_wait_gives_up_with_exit_3(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")
        r = self.helper("wait", "--who", "unit", "--max-wait", "1", "--poll", "1")
        self.assertEqual(r.returncode, 3, r.stdout + r.stderr)
        self.assertIn("unit is WAITING", r.stdout)
        self.assertIn("gave up", r.stdout)
        self.assertIn("NS_GATES_IGNORE_MEASUREMENT=1", r.stdout)

    def test_wait_proceeds_when_the_holder_ends(self):
        p = live_pid()
        self.owner(f"pid={p.pid}\nmeasurement=1\npurpose=short\n")
        waiter = subprocess.Popen(["bash", str(HELPER), "wait", "--max-wait", "20", "--poll", "1"],
                                  env=self.env, text=True, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT)
        try:
            first = _read_line_bounded(waiter.stdout, 60.0)     # end the holder only once the waiter is waiting
        except BaseException:
            waiter.kill()
            waiter.wait(timeout=5)
            raise
        self.assertIn("is WAITING", first)
        p.kill()
        p.wait(timeout=30)
        out, _ = waiter.communicate(timeout=30)
        out = first + out
        self.assertEqual(waiter.returncode, 0, out)
        self.assertIn("released after", out)

    def test_override_proceeds_loudly(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")
        r = self.helper("wait", "--who", "unit", "--max-wait", "60",
                        NS_GATES_IGNORE_MEASUREMENT="1")
        self.assertEqual(r.returncode, 0)
        self.assertIn("NOT waiting for a measurement lease", r.stderr)
        self.assertIn("IS held right now", r.stderr)

    def test_quiet_is_silent_on_a_clear_host(self):
        self.owner(f"pid={self.holder()}\npurpose=ordinary boot\n")
        for env in ({}, {"NS_GATES_IGNORE_MEASUREMENT": "1"}):
            with self.subTest(env=env):
                r = self.helper("wait", "--quiet", "--who", "unit", **env)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                self.assertEqual(r.stdout + r.stderr, "")
                self.assertFalse(self.receipts.exists())

    def test_quiet_still_reports_a_held_lease(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")
        r = self.helper("wait", "--quiet", "--who", "unit", "--max-wait", "1", "--poll", "1")
        self.assertEqual(r.returncode, 3)
        self.assertIn("unit is WAITING", r.stdout)

    def test_override_over_a_held_lease_writes_an_attributable_receipt(self):
        pid = self.holder()
        self.owner(f"pid={pid}\nmeasurement=1\npurpose=matrix arm Q7\n")
        r = self.helper("wait", "--who", "unit build", NS_GATES_IGNORE_MEASUREMENT="1")
        self.assertEqual(r.returncode, 0)
        self.assertIn("[MEASUREMENT-LEASE] RECEIPT ts=", r.stderr)
        lines = self.receipts.read_text().splitlines()
        self.assertEqual(len(lines), 1, lines)
        for want in ("who=unit build", "caller_pid=", f"HELD source={self.lock}/owner pid={pid}",
                     "purpose=matrix arm Q7"):
            self.assertIn(want, lines[0])

    def test_override_on_a_clear_host_writes_no_receipt(self):
        r = self.helper("wait", "--who", "unit", NS_GATES_IGNORE_MEASUREMENT="1")
        self.assertEqual(r.returncode, 0)
        self.assertIn("no measurement lease was held", r.stderr)
        self.assertFalse(self.receipts.exists())

    def test_unwritable_receipt_is_reported_not_fatal(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")
        r = self.helper("wait", NS_GATES_IGNORE_MEASUREMENT="1",
                        NS_MEASUREMENT_RECEIPTS=str(Path(self.tmp.name) / "no" / "such" / "file"))
        self.assertEqual(r.returncode, 0)
        self.assertIn("could not append the receipt", r.stderr)

    def test_usage_errors(self):
        self.assertEqual(self.helper("wait", "--max-wait", "soon").returncode, 2)
        self.assertEqual(self.helper("bogus").returncode, 2)


# A fixture Makefile that includes the REAL src/Unix/ns-measurement-lease.mk exactly as
# Makefile.in does.  Each target stands for a compile and leaves a marker when it runs.
FIXTURE_MAKEFILE = """\
include {mk}
all: a b
a b:
\t@echo $@ >> {ran}
clean:
\t@echo clean >> {ran}
"""


class MakeInclude(Fixture):
    def setUp(self):
        super().setUp()
        t = Path(self.tmp.name)
        self.ran = t / "ran"
        (t / "Makefile").write_text(
            FIXTURE_MAKEFILE.format(mk=LEASE_MK.name, ran=shlex.quote(str(self.ran))))
        self.env["NS_MEASUREMENT_HELPER"] = str(HELPER)

    def make(self, *args, **env):
        return subprocess.run(["make", "-C", self.tmp.name, "-I", str(LEASE_MK.parent), *args],
                              env={**self.env, **env},
                              text=True, capture_output=True, timeout=60)

    def ran_targets(self) -> list[str]:
        return self.ran.read_text().split() if self.ran.exists() else []

    def held(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")

    def test_makefile_in_includes_the_hold(self):
        self.assertIn("\ninclude ns-measurement-lease.mk\n", (UNIX / "Makefile.in").read_text())

    def test_machine_unit_tests_include_the_hold(self):
        # #2081 item 1: machine/unit-test compiles are held too, and the .mk's default helper
        # path resolves from src/machine exactly as it does from src/Unix.
        machine = UNIX.parent / "machine"
        self.assertIn("\n-include ../Unix/ns-measurement-lease.mk\n",
                      (machine / "Makefile").read_text())
        self.assertTrue((machine / "../../tools/ns-measurement-lease.sh").resolve().is_file())

    def test_clear_host_builds_exactly_as_before(self):
        self.owner(f"pid={self.holder()}\npurpose=ordinary boot\n")
        r = self.make()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(sorted(self.ran_targets()), ["a", "b"])
        self.assertNotIn("MEASUREMENT", r.stdout + r.stderr)
        self.assertNotIn("measurement", r.stdout + r.stderr)

    def test_held_past_bound_builds_nothing_even_under_j(self):
        self.held()
        r = self.make("-j4", NS_MEASUREMENT_WAIT="1", NS_MEASUREMENT_POLL="1")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.ran_targets(), [], "a target compiled while the lease was held")
        self.assertIn("is WAITING", r.stderr)
        self.assertIn("measurement lease: not building (helper exit 3", r.stderr)

    def test_wait_then_build_when_the_holder_ends(self):
        p = live_pid()
        self.owner(f"pid={p.pid}\nmeasurement=1\npurpose=short\n")
        m = subprocess.Popen(["make", "-C", self.tmp.name, "-I", str(LEASE_MK.parent), "-j2"],
                             env={**self.env, "NS_MEASUREMENT_POLL": "1", "NS_MEASUREMENT_WAIT": "20"},
                             text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            first = _read_line_bounded(m.stderr, 60.0)
        except BaseException:
            m.kill()
            m.wait(timeout=5)
            raise
        self.assertIn("is WAITING", first)
        self.assertEqual(self.ran_targets(), [])
        p.kill()
        p.wait(timeout=30)
        out, err = m.communicate(timeout=30)
        self.assertEqual(m.returncode, 0, first + out + err)
        self.assertIn("released after", err)
        self.assertEqual(sorted(self.ran_targets()), ["a", "b"])

    def test_override_builds_and_leaves_a_receipt(self):
        self.held()
        r = self.make(NS_GATES_IGNORE_MEASUREMENT="1")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(sorted(self.ran_targets()), ["a", "b"])
        self.assertIn("NOT waiting for a measurement lease", r.stderr)
        receipt = self.receipts.read_text()
        self.assertIn(f"who=make all in {Path(self.tmp.name).resolve()}", receipt)
        self.assertIn("(make pid ", receipt)

    def test_exempt_invocations_do_not_wait(self):
        self.held()
        wait = {"NS_MEASUREMENT_WAIT": "30", "NS_MEASUREMENT_POLL": "1"}
        for args, env, want in ((["clean"], {}, ["clean"]),
                                (["-n"], {}, []),
                                (["-pn"], {}, []),
                                ([], {"NS_MEASUREMENT_LEASE_WAITED": "1"}, ["a", "b"])):
            with self.subTest(args=args, env=env):
                if self.ran.exists():
                    self.ran.unlink()
                r = self.make(*args, **wait, **env)
                self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr)
                self.assertNotIn("WAITING", r.stderr)
                self.assertEqual(sorted(self.ran_targets()), want)

    def test_absent_helper_is_noted_not_fatal(self):
        self.held()
        r = self.make(NS_MEASUREMENT_HELPER=str(Path(self.tmp.name) / "absent.sh"))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("helper absent", r.stdout)
        self.assertEqual(sorted(self.ran_targets()), ["a", "b"])

    def test_helper_in_path_with_spaces_still_holds(self):
        self.held()
        spaced = Path(self.tmp.name) / "Application Support" / HELPER.name
        spaced.parent.mkdir(parents=True)
        spaced.write_text(HELPER.read_text())
        r = self.make(NS_MEASUREMENT_HELPER=str(spaced),
                      NS_MEASUREMENT_WAIT="1", NS_MEASUREMENT_POLL="1")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.ran_targets(), [])
        self.assertNotIn("helper absent", r.stdout)
        self.assertIn("is WAITING", r.stderr)


class Autogen(Fixture):
    """autogen.sh runs configure; held past the bound it stops before any generator."""

    def setUp(self):
        super().setUp()
        t = Path(self.tmp.name)
        self.unix = t / "SheepShaver" / "src" / "Unix"
        self.unix.mkdir(parents=True)
        (t / "SheepShaver" / "tools").mkdir()
        (t / "SheepShaver" / "tools" / HELPER.name).write_text(HELPER.read_text())
        (self.unix / "autogen.sh").write_text((UNIX / "autogen.sh").read_text())
        (self.unix / "configure.ac").write_text("")

    def autogen(self, **env):
        return subprocess.run(["sh", "./autogen.sh"], cwd=self.unix, env={**self.env, **env},
                              text=True, capture_output=True, timeout=60)

    def test_held_past_bound_does_not_configure(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")
        r = self.autogen(NS_MEASUREMENT_WAIT="1", NS_MEASUREMENT_POLL="1")
        self.assertEqual(r.returncode, 3, r.stdout + r.stderr)
        self.assertIn("is WAITING", r.stderr)
        self.assertIn("not configuring", r.stderr)
        self.assertNotIn("Running", r.stdout)
        self.assertFalse((self.unix / "configure").exists())


# gates.sh sourced for its library functions only; the receipt helpers it defines after the
# library cut-off are stubbed, so run_gate runs without a tier, a build or a receipt.
RUN_GATE = r'''
source "$1"
TIER=inner; TMPDIR_GATES="$2"
gate_started() { :; }; gate_receipt() { :; }; binary_receipt() { :; }
run_gate "fixture gate" none bash -c 'echo ran > "$0"' "$3"
echo "rc=$?"
'''


class GatesIntegration(Fixture):
    def run_gate(self, **env):
        marker = Path(self.tmp.name) / "command-ran"
        r = subprocess.run(["bash", "-c", RUN_GATE, "t", str(GATES), self.tmp.name, str(marker)],
                           env={**self.env, "GATES_LIB_ONLY": "1", **env}, text=True,
                           capture_output=True, timeout=60)
        return r, marker.exists()

    def test_clear_host_runs_the_gate_silently(self):
        self.owner(f"pid={self.holder()}\npurpose=ordinary boot\n")
        r, ran = self.run_gate()
        self.assertTrue(ran)
        self.assertIn("GATE fixture gate: PASS", r.stdout)
        self.assertNotIn("MEASUREMENT", r.stdout)

    def test_held_past_bound_is_unmeasured_and_not_run(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")
        r, ran = self.run_gate(NS_MEASUREMENT_WAIT="1", NS_MEASUREMENT_POLL="1")
        self.assertFalse(ran, "the gated command ran while a measurement lease was held")
        self.assertIn("GATE fixture gate: UNMEASURED (scored measurement lease held", r.stdout)
        self.assertIn("rc=1", r.stdout)

    def test_override_runs_the_gate_and_says_so(self):
        self.owner(f"pid={self.holder()}\nmeasurement=1\npurpose=matrix arm\n")
        r, ran = self.run_gate(NS_GATES_IGNORE_MEASUREMENT="1")
        self.assertTrue(ran)
        self.assertIn("GATE fixture gate: PASS", r.stdout)
        self.assertIn("NOT waiting for a measurement lease", r.stderr)

    def test_missing_helper_is_noted_not_fatal(self):
        r, ran = self.run_gate(GATES_MEASUREMENT_HELPER=str(Path(self.tmp.name) / "absent.sh"))
        self.assertTrue(ran)
        self.assertIn("measurement-lease helper absent", r.stdout)

    def test_qos_refuses_an_unknown_class_before_any_work(self):
        r = subprocess.run(["bash", str(GATES), "inner"], env={**self.env, "NS_GATES_QOS": "turbo",
                                                                "GATES_TMPDIR": self.tmp.name},
                           text=True, capture_output=True, timeout=60)
        self.assertEqual(r.returncode, 2)
        self.assertIn("NS_GATES_QOS must be 'utility' or 'background'", r.stderr)
        self.assertFalse((Path(self.tmp.name) / "invocation.json").exists())


if __name__ == "__main__":
    unittest.main()
