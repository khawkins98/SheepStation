#!/usr/bin/env python3
"""Every host test subprocess outside SheepShaver/e2e has a finite bound (#3585, part of #3541).

WHY (technical): an untimed subprocess.run() on a freshly compiled, unsigned temporary binary sat
at _dyld_start for ~13 minutes during macOS launch evaluation and pinned a /tmp/ns-gates-lock slot
until someone killed it by hand (#3541). Phase 1 (#3546) bounded the ten scripts the machine
Makefile runs and guards them in SheepShaver/src/machine/check_machine_py_timeouts_test.py; the
E2E slice is guarded by #3581. This module owns the rest of the original audit: the host test and
test-driver suites. Plain terms: no test in these directories may wait forever on a child.

WHAT IS CHECKED, per covered file (an AST scan; nothing is executed):
  * qualified blocking calls  subprocess.run/call/check_call/check_output(...)  -- including
    through `import subprocess as <alias>` -- need an explicit, non-None timeout= keyword;
  * direct calls of those names imported with `from subprocess import ...` need the same;
  * any .wait() or .communicate() call with no positional argument and no timeout= keyword (the
    blocking points of a Popen) is untimed, unless the receiver is named in NON_SUBPROCESS_WAITS
    for that file (a threading object, say), counted exactly;
  * a blocking subprocess function referenced as a value instead of called (getattr(subprocess,
    ...), `f = subprocess.run`, passing it as an argument) is DYNAMIC dispatch: its call sites
    cannot be checked here, so each must be listed, counted, in DYNAMIC_ALLOWED.
  * `ns-measurement-lease.sh wait` may stay untimed: it bounds itself (--max-wait, default
    NS_MEASUREMENT_WAIT or 7200 s), and a shorter subprocess bound would turn a legitimate queue
    behind a scored measurement into a test failure (the #3541 lease admission contract).

WHAT IT DOES NOT ESTABLISH: that a bound is the RIGHT size (that is chosen per call and recorded
in #3585), that a timed-out child's own descendants are reaped (subprocess.run kills and reaps
only its direct child), or anything about code outside COVERED_PATTERNS. subprocess.Popen itself
is not a blocking call and is not flagged; its blocking points (.wait/.communicate) are.

RATCHET: PENDING maps each covered file not yet converted to its exact finding count. A pending
file that gains a finding fails; one that loses findings fails until its count is lowered; one
that reaches zero must be removed. A covered file outside PENDING must have zero findings.
"""

import ast
import subprocess
import sys
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

COVERED_PATTERNS = (
    "SheepShaver/tools/test_*.py",
    "tools/test_*.py",
    "tools/check_*.py",
    "SheepShaver/src/machine/*.py",
    "SheepShaver/src/machine/**/*.py",
    "SheepShaver/jit-test/*.py",
    "SheepShaver/jit-test/**/*.py",
    # CI-run compile/run test drivers whose names do not match test_*.py (machine-tests.yml).
    "SheepShaver/tools/lane-visibility-audit-test.py",
    "SheepShaver/tools/instrument-guard-mutation.py",
)
MACHINE_GUARD = "SheepShaver/src/machine/check_machine_py_timeouts_test.py"
BLOCKING = ("run", "call", "check_call", "check_output")
LEASE_TOOL = "ns-measurement-lease.sh"

# Files whose bounds are owned elsewhere: the Phase-1 machine guard's own scripts (read from that
# guard below, so the two lists cannot drift). NOT covered here, and tracked as follow-up work
# rather than solved: tools/unittest_fanout.py, the runner that executes whole test modules
# (some take > 1000 s on CI); it waits on each module untimed, and it also runs under the local
# tools/task-observer gates, where no CI job timeout applies. A per-module bound there is a
# policy choice (what a module may cost), not a per-call bound like the ones checked here.
OWNED_ELSEWHERE_REASON = "Phase 1 machine guard (#3546)"

# {file: {receiver source text: count}} for .wait() receivers that are not subprocesses.
NON_SUBPROCESS_WAITS = {
    # threading.Barrier(2) released by the two contender threads it starts, not a child process.
    "SheepShaver/tools/test_native_hfsplus.py": {"barrier": 1},
}

# {file: count} of deliberate dynamic references to a blocking subprocess function.
DYNAMIC_ALLOWED = {
}

# Exact remaining findings per file. Ratchet closed (#3635): every covered file has zero findings.
PENDING = {}


def covered_files():
    out = subprocess.run(["git", "ls-files", "--", *COVERED_PATTERNS], cwd=ROOT, capture_output=True,
                         text=True, check=True, timeout=60).stdout.split()
    return sorted(set(out))


def phase1_scripts():
    """The machine guard's MACHINE_SCRIPTS tuple, read from its source."""
    tree = ast.parse((ROOT / MACHINE_GUARD).read_text(encoding="utf-8"))
    for node in tree.body:
        if (isinstance(node, ast.Assign) and len(node.targets) == 1
                and isinstance(node.targets[0], ast.Name) and node.targets[0].id == "MACHINE_SCRIPTS"):
            return {"SheepShaver/src/machine/" + v for v in ast.literal_eval(node.value)}
    raise AssertionError(f"MACHINE_SCRIPTS not found in {MACHINE_GUARD}")


def _timed(call):
    for kw in call.keywords:
        if kw.arg == "timeout":
            return not (isinstance(kw.value, ast.Constant) and kw.value.value is None)
    return False


def _is_lease_wait(call):
    if not call.args or not isinstance(call.args[0], (ast.List, ast.Tuple)) or len(call.args[0].elts) < 2:
        return False
    exe, sub = call.args[0].elts[0], call.args[0].elts[1]
    named = any(isinstance(n, ast.Constant) and isinstance(n.value, str) and n.value.endswith(LEASE_TOOL)
                for n in ast.walk(exe))
    return named and isinstance(sub, ast.Constant) and sub.value == "wait"


def audit_source(name, source):
    """Return {"untimed": [lines], "waits": [(line, receiver)], "dynamic": [lines],
    "lease": [lines], "direct": n, "qualified": n} for one Python source."""
    tree = ast.parse(source, filename=name)
    modules, direct = {"subprocess"}, {}
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for a in node.names:
                if a.name == "subprocess":
                    modules.add(a.asname or "subprocess")
        elif isinstance(node, ast.ImportFrom) and node.module == "subprocess":
            for a in node.names:
                if a.name in BLOCKING:
                    direct[a.asname or a.name] = a.name
    res = {"untimed": [], "waits": [], "dynamic": [], "lease": [], "direct": 0, "qualified": 0}
    called = set()

    def subprocess_attr(node):
        return (isinstance(node, ast.Attribute) and isinstance(node.value, ast.Name)
                and node.value.id in modules and node.attr in BLOCKING)

    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        fn = node.func
        kind = None
        if subprocess_attr(fn):
            kind = "qualified"
            called.add(id(fn))
        elif isinstance(fn, ast.Name) and fn.id in direct:
            kind = "direct"
            called.add(id(fn))
        elif (isinstance(fn, ast.Name) and fn.id == "getattr" and node.args
              and isinstance(node.args[0], ast.Name) and node.args[0].id in modules):
            res["dynamic"].append(node.lineno)
        elif (isinstance(fn, ast.Attribute) and fn.attr in ("wait", "communicate")
              and not node.args and not _timed(node)):
            res["waits"].append((node.lineno, ast.unparse(fn.value)))
        if kind:
            res[kind] += 1
            if not _timed(node):
                (res["lease"] if _is_lease_wait(node) else res["untimed"]).append(node.lineno)
    for node in ast.walk(tree):
        if subprocess_attr(node) and id(node) not in called:
            res["dynamic"].append(node.lineno)
        elif isinstance(node, ast.Name) and node.id in direct and isinstance(node.ctx, ast.Load) \
                and id(node) not in called:
            res["dynamic"].append(node.lineno)
    for key in ("untimed", "dynamic", "lease"):
        res[key].sort()
    res["waits"].sort()
    return res


def ratchet_problems(found_by_file, pending):
    """Compare {file: [findings]} for every covered file against PENDING; return problems."""
    problems = []
    for name, found in sorted(found_by_file.items()):
        if name in pending:
            if len(found) != pending[name]:
                problems.append(f"{name}: PENDING says {pending[name]} findings, found {len(found)}"
                                + ("" if found else " (remove it from PENDING)"))
        else:
            problems.extend(found)
    problems += [f"{name}: in PENDING but not a covered file" for name in sorted(set(pending) - set(found_by_file))]
    return problems


def findings(name, res):
    """Countable findings after the per-file allowances."""
    allowed = dict(NON_SUBPROCESS_WAITS.get(name, {}))
    waits = []
    for line, receiver in res["waits"]:
        if allowed.get(receiver, 0) > 0:
            allowed[receiver] -= 1
        else:
            waits.append(f"{name}:{line}: untimed {receiver}.wait/communicate()")
    out = [f"{name}:{line}: untimed subprocess call" for line in res["untimed"]] + waits
    dyn = res["dynamic"]
    if len(dyn) != DYNAMIC_ALLOWED.get(name, 0):
        out += [f"{name}:{line}: dynamic subprocess reference (allowed {DYNAMIC_ALLOWED.get(name, 0)})"
                for line in dyn] or [f"{name}: DYNAMIC_ALLOWED lists {DYNAMIC_ALLOWED.get(name)} but none found"]
    return out, allowed


class HostSubprocessTimeouts(unittest.TestCase):
    maxDiff = None

    def test_covered_files_have_no_unbounded_subprocess_waits(self):
        owned = phase1_scripts()
        files = covered_files()
        self.assertGreater(len(files), 100, "the covered set collapsed; check COVERED_PATTERNS")
        self.assertTrue(owned <= set(files), "a Phase-1 script left the covered set")
        problems, census = [], {"files": 0, "qualified": 0, "direct": 0, "lease": 0, "dynamic": 0}
        found_by_file = {}
        for name in files:
            if name in owned:
                continue
            res = audit_source(name, (ROOT / name).read_text(encoding="utf-8"))
            census["files"] += 1
            for key in ("qualified", "direct"):
                census[key] += res[key]
            census["lease"] += len(res["lease"])
            census["dynamic"] += len(res["dynamic"])
            found, unused = findings(name, res)
            if any(unused.values()):
                problems.append(f"{name}: NON_SUBPROCESS_WAITS entry not matched: {unused}")
            found_by_file[name] = found
        problems += ratchet_problems(found_by_file, PENDING)
        for table in (NON_SUBPROCESS_WAITS, DYNAMIC_ALLOWED):
            for name in table:
                if name not in files:
                    problems.append(f"{name}: allowance for a file that is not covered")
        print(f"\nHOST-SUBPROCESS-AUDIT files={census['files']} qualified={census['qualified']} "
              f"direct={census['direct']} lease-waits={census['lease']} dynamic={census['dynamic']} "
              f"pending-files={len(PENDING)} pending-findings={sum(PENDING.values())}", file=sys.stderr)
        self.assertEqual(problems, [], "\n".join(problems))

    def test_lease_waits_are_the_only_untimed_calls_allowed(self):
        lease = {}
        for name in covered_files():
            if name in phase1_scripts():
                continue
            lines = audit_source(name, (ROOT / name).read_text(encoding="utf-8"))["lease"]
            if lines:
                lease[name] = len(lines)
        # Each is `ns-measurement-lease.sh wait` with the script's own --max-wait bound; a new
        # one must be added here deliberately, so an admission wait cannot spread unreviewed.
        self.assertEqual(lease, {
            "SheepShaver/tools/test_native_transition_producer.py": 1,
            "SheepShaver/tools/test_usb_absolute_observation.py": 1,
        })

    def test_controls_the_audit_rejects_each_unbounded_form(self):
        cases = {
            "qualified untimed": ("import subprocess\nsubprocess.run(['x'])\n", "untimed", [2]),
            "timeout=None": ("import subprocess\nsubprocess.run(['x'], timeout=None)\n", "untimed", [2]),
            "check_output": ("import subprocess\nsubprocess.check_output(['x'])\n", "untimed", [2]),
            "call": ("import subprocess\nsubprocess.call(['x'])\n", "untimed", [2]),
            "check_call": ("import subprocess\nsubprocess.check_call(['x'])\n", "untimed", [2]),
            "aliased module": ("import subprocess as sp\nsp.run(['x'])\n", "untimed", [2]),
            "direct from-import": ("from subprocess import run\nrun(['x'])\n", "untimed", [2]),
            "direct alias": ("from subprocess import check_output as co\nco(['x'])\n", "untimed", [2]),
            "lease wait elsewhere is not a bare name": (
                "import subprocess\nsubprocess.run(['ns-measurement-lease.sh.bak', 'wait'])\n", "untimed", [2]),
            "lease check is not a wait": (
                "import subprocess\nsubprocess.run(['tools/ns-measurement-lease.sh', 'check'])\n", "untimed", [2]),
            "getattr dispatch": ("import subprocess\ngetattr(subprocess, 'run')(['x'])\n", "dynamic", [2]),
            "function as value": ("import subprocess\nf = subprocess.run\nf(['x'])\n", "dynamic", [2]),
            "from-import as value": ("from subprocess import run\nmap(run, [['x']])\n", "dynamic", [2]),
            "partial": ("import functools, subprocess\nfunctools.partial(subprocess.run, ['x'])()\n",
                        "dynamic", [2]),
        }
        for label, (src, key, lines) in cases.items():
            with self.subTest(label):
                self.assertEqual(audit_source("synthetic.py", src)[key], lines)
        waits = audit_source("synthetic.py", "import subprocess\np = subprocess.Popen(['x'])\np.wait()\n"
                             "p.communicate()\np.wait(5)\np.wait(timeout=5)\np.communicate(b'', 5)\n"
                             "p.wait(timeout=None)\n")["waits"]
        self.assertEqual(waits, [(3, "p"), (4, "p"), (8, "p")])
        clean = audit_source("synthetic.py", "import subprocess\nfrom subprocess import run\n"
                             "subprocess.run(['x'], timeout=30)\nrun(['x'], timeout=1.5)\n"
                             "subprocess.run(['tools/ns-measurement-lease.sh', 'wait'], check=True)\n")
        self.assertEqual((clean["untimed"], clean["dynamic"], clean["lease"]), ([], [], [5]))
        self.assertEqual((clean["qualified"], clean["direct"]), (2, 1))

    def test_controls_the_ratchet_and_allowances_fail_when_wrong(self):
        res = audit_source("f.py", "import threading\nb = threading.Barrier(2)\nb.wait()\n")
        found, unused = findings("f.py", res)
        self.assertEqual(found, ["f.py:3: untimed b.wait/communicate()"])
        NON_SUBPROCESS_WAITS["f.py"] = {"b": 1}
        try:
            found, unused = findings("f.py", res)
            self.assertEqual((found, unused), ([], {"b": 0}))
            found, unused = findings("f.py", audit_source("f.py", "x = 1\n"))
            self.assertEqual(unused, {"b": 1})   # an unmatched allowance is reported by the caller
        finally:
            del NON_SUBPROCESS_WAITS["f.py"]
        dyn = audit_source("f.py", "import subprocess\nf = subprocess.run\n")
        self.assertEqual(len(findings("f.py", dyn)[0]), 1)
        DYNAMIC_ALLOWED["f.py"] = 1
        try:
            self.assertEqual(findings("f.py", dyn)[0], [])
            self.assertEqual(len(findings("f.py", audit_source("f.py", "x = 1\n"))[0]), 1)
        finally:
            del DYNAMIC_ALLOWED["f.py"]

    def test_controls_the_pending_ratchet_moves_only_deliberately(self):
        one = ["a.py:1: untimed subprocess call"]
        self.assertEqual(ratchet_problems({"a.py": one, "b.py": []}, {"a.py": 1}), [])
        self.assertEqual(ratchet_problems({"b.py": one}, {}), one)              # new finding
        self.assertEqual(len(ratchet_problems({"a.py": one * 2}, {"a.py": 1})), 1)  # regressed
        self.assertIn("remove it", ratchet_problems({"a.py": []}, {"a.py": 1})[0])  # fixed, stale
        self.assertIn("not a covered", ratchet_problems({}, {"gone.py": 1})[0])

    def test_finite_expiry_control_kills_and_reaps_the_child(self):
        # The bound this guard requires must actually end a stuck child, not only raise.
        start = time.monotonic()
        with self.assertRaises(subprocess.TimeoutExpired) as ctx:
            subprocess.run([sys.executable, "-c", "import time; time.sleep(60)"], timeout=0.5,
                           capture_output=True)
        self.assertLess(time.monotonic() - start, 30)
        self.assertEqual(ctx.exception.timeout, 0.5)
        proc = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        try:
            with self.assertRaises(subprocess.TimeoutExpired):
                proc.wait(timeout=0.2)
        finally:
            proc.kill()
            self.assertEqual(proc.wait(timeout=30), -9)


if __name__ == "__main__":
    unittest.main()
