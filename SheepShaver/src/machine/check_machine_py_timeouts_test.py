#!/usr/bin/env python3
"""Verify that portable/machine Python test runners bound subprocess calls.

Why this exists (#3541):
An untimed subprocess.run() on a freshly compiled unsigned test binary hung at
_dyld_start for ~13 minutes during macOS launch evaluation, holding a shared
/tmp/ns-gates-lock slot indefinitely. All 10 Python scripts executed by
SheepShaver/src/machine/Makefile (`test` and `check-portable`) must bound
every subprocess.run() (and sibling call/check_call/check_output/Popen) with
an explicit non-None timeout=.

Two narrow, counted allowances exist so neither can silently widen:
1. `tools/ns-measurement-lease.sh wait` in test_ata_production_memory_join.py
   (waiting for an active scored-measurement lease can legitimately exceed 30s).
2. The single `subprocess.Popen` in check_serial_unix_open_test.py's
   `test_failed_open_reaps_pty_child_without_hanging`, which immediately enters
   `proc.wait(timeout=1.5)` and kills its process group in `finally`.
Pinning each allowance to exactly 1 call ensures future untimed calls fail.
"""

import ast
from pathlib import Path
import subprocess
import sys
import unittest

MACHINE_DIR = Path(__file__).resolve().parent

MACHINE_SCRIPTS = (
    "check_serial_open_alloc_test.py",
    "check_serial_unix_open_test.py",
    "check_display_bridge_geometry_test.py",
    "check_named_resource_match_test.py",
    "check_rsrc_patch_bounds_test.py",
    "check_rsrc_search_test.py",
    "check_sdl3_clut_bounds_test.py",
    "check_sdl3_pixmap_bounds_test.py",
    "check_string_fastpath_test.py",
    "test_ata_production_memory_join.py",
)

LEASE_WAIT_SCRIPT = "test_ata_production_memory_join.py"
BOUNDED_POPEN_SCRIPT = "check_serial_unix_open_test.py"
BOUNDED_POPEN_FUNC = "test_failed_open_reaps_pty_child_without_hanging"
FORBIDDEN_UNTIMED_ATTRS = ("call", "check_call", "check_output")


def _contains_str_suffix(node, suffix):
    return any(
        isinstance(sub, ast.Constant)
        and isinstance(sub.value, str)
        and sub.value.endswith(suffix)
        for sub in ast.walk(node)
    )


def _is_lease_wait_call(script_name, call_node):
    """Return True only for `tools/ns-measurement-lease.sh wait` in test_ata_production_memory_join.py."""
    if script_name != LEASE_WAIT_SCRIPT or not call_node.args:
        return False
    cmd_arg = call_node.args[0]
    if not isinstance(cmd_arg, (ast.List, ast.Tuple)) or len(cmd_arg.elts) < 2:
        return False
    exe_expr, subcmd_expr = cmd_arg.elts[0], cmd_arg.elts[1]
    return (
        _contains_str_suffix(exe_expr, "tools/ns-measurement-lease.sh")
        and isinstance(subcmd_expr, ast.Constant)
        and subcmd_expr.value == "wait"
    )


def _has_non_none_timeout(call_node):
    for kw in call_node.keywords:
        if kw.arg == "timeout":
            # Literal timeout=None disables the bound just like omitting it.
            if isinstance(kw.value, ast.Constant) and kw.value.value is None:
                return False
            return True
    return False


def _is_subprocess_call(node, attr_name=None):
    if not isinstance(node, ast.Call) or not isinstance(node.func, ast.Attribute):
        return False
    func = node.func
    if not (isinstance(func.value, ast.Name) and func.value.id == "subprocess"):
        return False
    return attr_name is None or func.attr == attr_name


def _collect_bounded_popen_ids(script_name, tree):
    """Return AST node ids of the strictly allowed bounded Popen calls."""
    if script_name != BOUNDED_POPEN_SCRIPT:
        return set()

    allowed_ids = set()
    for node in ast.walk(tree):
        if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            continue
        if node.name != BOUNDED_POPEN_FUNC:
            continue

        # Collect `<var>.wait(timeout=<non-None>)` line numbers in this function.
        timed_waits = {}
        for sub in ast.walk(node):
            if (
                isinstance(sub, ast.Call)
                and isinstance(sub.func, ast.Attribute)
                and isinstance(sub.func.value, ast.Name)
                and sub.func.attr == "wait"
                and _has_non_none_timeout(sub)
            ):
                timed_waits.setdefault(sub.func.value.id, []).append(sub.lineno)

        for sub in ast.walk(node):
            if (
                isinstance(sub, ast.Assign)
                and len(sub.targets) == 1
                and isinstance(sub.targets[0], ast.Name)
                and _is_subprocess_call(sub.value, "Popen")
            ):
                var_name = sub.targets[0].id
                wait_lines = timed_waits.get(var_name, [])
                if any(wline > sub.value.lineno for wline in wait_lines):
                    allowed_ids.add(id(sub.value))
    return allowed_ids


def audit_script_source(script_name, source_text):
    """Audit one Python source string for untimed subprocess calls.

    Returns (total_runs, untimed_lines, exempt_lines, bounded_popen_lines, evasion_errors).
    """
    tree = ast.parse(source_text, filename=script_name)
    total_runs = 0
    untimed_lines = []
    exempt_lines = []
    bounded_popen_lines = []
    evasion_errors = []
    allowed_popen_ids = _collect_bounded_popen_ids(script_name, tree)

    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                if alias.name == "subprocess" and alias.asname is not None:
                    evasion_errors.append(
                        f"{script_name}:{node.lineno}: aliased import subprocess as {alias.asname}"
                    )
        elif isinstance(node, ast.ImportFrom) and node.module == "subprocess":
            evasion_errors.append(
                f"{script_name}:{node.lineno}: from subprocess import bypasses subprocess.run check"
            )
        elif _is_subprocess_call(node):
            attr = node.func.attr
            if attr == "run":
                total_runs += 1
                if not _has_non_none_timeout(node):
                    if _is_lease_wait_call(script_name, node):
                        exempt_lines.append(node.lineno)
                    else:
                        untimed_lines.append(node.lineno)
            elif attr == "Popen":
                if id(node) in allowed_popen_ids:
                    bounded_popen_lines.append(node.lineno)
                else:
                    evasion_errors.append(
                        f"{script_name}:{node.lineno}: untimed/disallowed subprocess.Popen()"
                    )
            elif attr in FORBIDDEN_UNTIMED_ATTRS and not _has_non_none_timeout(node):
                evasion_errors.append(
                    f"{script_name}:{node.lineno}: untimed subprocess.{attr}()"
                )

    return total_runs, untimed_lines, exempt_lines, bounded_popen_lines, evasion_errors


class MachinePyTimeoutsTest(unittest.TestCase):
    def test_all_machine_scripts_have_explicit_subprocess_timeouts(self):
        untimed = []
        exempt = []
        bounded_popens = []
        evasions = []
        run_counts = {}

        for script_name in MACHINE_SCRIPTS:
            script_path = MACHINE_DIR / script_name
            self.assertTrue(script_path.is_file(), f"missing target script: {script_path}")
            (
                total_runs,
                script_untimed,
                script_exempt,
                script_popens,
                script_evasions,
            ) = audit_script_source(
                script_name, script_path.read_text(encoding="utf-8")
            )
            self.assertGreater(
                total_runs, 0, f"{script_name} matched 0 subprocess.run calls"
            )
            run_counts[script_name] = total_runs
            for line in script_untimed:
                untimed.append(f"{script_name}:{line}")
            for line in script_exempt:
                exempt.append(f"{script_name}:{line}")
            for line in script_popens:
                bounded_popens.append(f"{script_name}:{line}")
            evasions.extend(script_evasions)

        self.assertEqual(evasions, [], "unsupported subprocess call/import pattern:\n" + "\n".join(evasions))
        self.assertEqual(untimed, [], "untimed subprocess.run call(s):\n" + "\n".join(untimed))
        self.assertEqual(
            len(exempt),
            1,
            f"expected exactly 1 tools/ns-measurement-lease.sh wait exemption, found {len(exempt)}: {exempt}",
        )
        self.assertTrue(
            exempt[0].startswith(f"{LEASE_WAIT_SCRIPT}:"),
            f"unexpected exemption location: {exempt}",
        )
        self.assertEqual(
            len(bounded_popens),
            1,
            f"expected exactly 1 bounded subprocess.Popen call, found {len(bounded_popens)}: {bounded_popens}",
        )
        self.assertTrue(
            bounded_popens[0].startswith(f"{BOUNDED_POPEN_SCRIPT}:"),
            f"unexpected Popen location: {bounded_popens}",
        )
        self.assertEqual(len(run_counts), 10)

    def test_ast_guard_catches_untimed_and_broad_exemptions(self):
        """Negative controls proving the AST check rejects untimed, evasion, and over-exempted calls."""
        _, bad_lines, _, _, bad_evasions = audit_script_source(
            "synthetic.py",
            "import subprocess\nsubprocess.run(['echo', 'hi'])\n",
        )
        self.assertEqual(bad_lines, [2])
        self.assertEqual(bad_evasions, [])

        _, none_lines, _, _, _ = audit_script_source(
            "synthetic.py",
            "import subprocess\nsubprocess.run(['echo', 'hi'], timeout=None)\n",
        )
        self.assertEqual(none_lines, [2])

        # Lease-wait exemption is scoped strictly to tools/ns-measurement-lease.sh in test_ata_production_memory_join.py.
        _, cross_file_lines, cross_exempt, _, _ = audit_script_source(
            "other_script.py",
            "import subprocess\nsubprocess.run(['tools/ns-measurement-lease.sh', 'wait'], check=True)\n",
        )
        self.assertEqual(cross_file_lines, [2])
        self.assertEqual(cross_exempt, [])

        _, bare_lease_lines, bare_lease_exempt, _, _ = audit_script_source(
            LEASE_WAIT_SCRIPT,
            "import subprocess\nsubprocess.run(['ns-measurement-lease.sh', 'wait'], check=True)\n",
        )
        self.assertEqual(bare_lease_lines, [2])
        self.assertEqual(bare_lease_exempt, [])

        _, join_untimed, join_exempt, _, _ = audit_script_source(
            LEASE_WAIT_SCRIPT,
            "import subprocess\n"
            "subprocess.run(['tools/ns-measurement-lease.sh', 'wait'], check=True)\n"
            "subprocess.run(['tools/ns-measurement-lease.sh', 'wait'], check=True)\n",
        )
        self.assertEqual(join_untimed, [])
        self.assertEqual(len(join_exempt), 2)

        # Untimed Popen (both chained and assigned without timed wait), call/check_call/check_output,
        # and import aliases/from-imports must all be rejected.
        for snippet in (
            "import subprocess\nsubprocess.Popen(['ls']).wait()\n",
            "import subprocess\np = subprocess.Popen(['ls'])\np.wait()\n",
            f"import subprocess\ndef {BOUNDED_POPEN_FUNC}():\n    p = subprocess.Popen(['ls'])\n    p.wait()\n",
            f"import subprocess\ndef {BOUNDED_POPEN_FUNC}():\n    p = subprocess.Popen(['ls'])\n    p.wait(timeout=None)\n",
            "import subprocess\nsubprocess.call(['echo', 'hi'])\n",
            "import subprocess\nsubprocess.check_call(['echo', 'hi'])\n",
            "import subprocess\nsubprocess.check_output(['echo', 'hi'])\n",
            "from subprocess import run\nrun(['echo', 'hi'])\n",
            "import subprocess as sp\nsp.run(['echo', 'hi'])\n",
        ):
            with self.subTest(snippet=snippet):
                _, _, _, popens, evasions = audit_script_source(BOUNDED_POPEN_SCRIPT, snippet)
                self.assertEqual(popens, [])
                self.assertEqual(len(evasions), 1)

        # Even valid bounded Popen calls are rejected if more than 1 appears.
        _, _, _, two_popens, two_evasions = audit_script_source(
            BOUNDED_POPEN_SCRIPT,
            "import subprocess\n"
            f"def {BOUNDED_POPEN_FUNC}():\n"
            "    p1 = subprocess.Popen(['ls'])\n"
            "    p1.wait(timeout=1.5)\n"
            "    p2 = subprocess.Popen(['ls'])\n"
            "    p2.wait(timeout=1.5)\n",
        )
        self.assertEqual(two_evasions, [])
        self.assertEqual(len(two_popens), 2)

    def test_subprocess_timeout_positive_control(self):
        with self.assertRaises(subprocess.TimeoutExpired):
            subprocess.run(
                [sys.executable, "-c", "import time; time.sleep(5)"],
                timeout=0.1,
                capture_output=True,
            )


if __name__ == "__main__":
    unittest.main()
