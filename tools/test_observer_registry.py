#!/usr/bin/env python3
"""Offline observer registry checks for lane inputs, C++ readers and fixtures.

The lane ratchet (#1573) follows same-directory Python imports and statically
evaluable os.path joins from the three lane entry points. The selector controls
pin reviewed C++ inputs, their direct fixtures and both sides of the RPC links.
Neither check discovers an arbitrary C++ include graph or infers observer semantics.
"""
import ast
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ENTRY_POINTS = (
    "SheepShaver/tools/diagnostics/lane-visibility-audit.py",
    "SheepShaver/tools/tests/lane-visibility-audit-test.py",
    "SheepShaver/tools/tests/test_lane_visibility_audit.py",
)
REGISTRY = "tools/observer-tier-surfaces.txt"
CPP_CONTROLS = (
    "SheepShaver/src/Unix/rpc.h",
    "SheepShaver/src/Unix/rpc_unix.cpp",
    "SheepShaver/src/ui_introspect_text.h",
    "SheepShaver/src/ui_introspect_test.cpp",
    "SheepShaver/src/include/ns_observer_snapshot_lock.h",
    "SheepShaver/src/include/ns_dispatch_observe.h",
    "SheepShaver/src/include/ns_altivec_fallback_census.h",
    "SheepShaver/src/machine/tests/test_ns_altivec_fallback_census.cpp",
    "SheepShaver/src/include/nk_dr_boundary_observer.h",
    "SheepShaver/src/include/process_census_entry_diag.h",
    "SheepShaver/src/include/ns_trace_buffer.h",
    "SheepShaver/src/machine/tests/test_ns_trace_buffer.cpp",
    "SheepShaver/src/machine/nk_dr_stack_transition_table.inc",
    "SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/wp4-context-native-fixture.inc",
    "SheepShaver/src/include/ns_native_transition_observer.h",
    "SheepShaver/src/include/ns_wp3_line_witness.h",
    "SheepShaver/src/include/exc_core.h",
    "SheepShaver/src/kpx_cpu/src/cpu/ppc/ui_auth.h",
    "SheepShaver/src/kpx_cpu/src/cpu/ppc/vm_caller_continuation.h",
    "SheepShaver/src/include/paged_mmu_live.h",
    "SheepShaver/src/include/ns_instrument_guard.h",
    "SheepShaver/src/guest_ptr_bounds.h",
    "SheepShaver/src/guest_ptr_bounds_test.cpp",
    "SheepShaver/src/disk_repair.cpp",
    "SheepShaver/src/disk_repair.h",
    "SheepShaver/src/disk_repair_text.h",
    "SheepShaver/src/disk_repair_test.cpp",
)
# The outer ObserverRoute fixture copies CPP_CONTROLS into its inventory tree.
# These tool tests belong only in the inner selector fixtures so that the
# synthetic inventory does not discover extra test modules.
DISK_REPAIR_TOOL_CONTROLS = (
    "SheepShaver/tools/tests/test_disk_repair_debug_source.py",
    "SheepShaver/tools/tests/test_disk_repair_memory.py",
)


def static_value(node, names):
    """Interpret only the path idioms used by the lane tools; never execute them."""
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value
    if isinstance(node, ast.Name):
        return names[node.id]
    if isinstance(node, ast.Call):
        funcs = {"os.path.dirname": os.path.dirname, "os.path.abspath": os.path.abspath,
                 "os.path.realpath": os.path.realpath, "os.path.normpath": os.path.normpath,
                 "os.path.join": os.path.join}
        fn = funcs[ast.unparse(node.func)]
        if node.keywords:
            raise ValueError("unsupported path keywords")
        return fn(*(static_value(arg, names) for arg in node.args))
    raise ValueError("not a static path")


def lane_inputs(root):
    root = root.resolve()
    pending = [root / path for path in ENTRY_POINTS]
    found = set()
    while pending:
        path = pending.pop()
        relative = path.relative_to(root).as_posix()
        if relative in found:
            continue
        if not path.is_file():
            raise ValueError(f"derived lane input missing: {relative}")
        found.add(relative)
        if path.suffix != ".py":
            continue
        tree = ast.parse(path.read_text(), filename=str(path))
        names = {"__file__": str(path)}
        # Globals are evaluated in source order. Unresolved runtime variables
        # (notably mutation scratch paths) are outside this bounded derivation.
        for node in tree.body:
            if isinstance(node, ast.Assign):
                try:
                    value = static_value(node.value, names)
                except (KeyError, ValueError, TypeError):
                    continue
                for target in node.targets:
                    if isinstance(target, ast.Name):
                        names[target.id] = value
        for node in ast.walk(tree):
            if isinstance(node, (ast.Import, ast.ImportFrom)):
                modules = ([alias.name for alias in node.names] if isinstance(node, ast.Import)
                           else [node.module] if node.module else [])
                for module in modules:
                    candidate = path.parent / (module.replace(".", "/") + ".py")
                    if candidate.is_file():
                        pending.append(candidate)
            if isinstance(node, ast.Call) and ast.unparse(node.func) == "os.path.join":
                try:
                    candidate = Path(static_value(node, names))
                except (KeyError, ValueError, TypeError):
                    continue
                # Count named source/data inputs even if removed from disk. Do
                # not mistake generated scratch files for repository owners.
                if candidate.is_absolute() and candidate.suffix in {".py", ".json", ".cpp", ".h"}:
                    candidate = Path(os.path.normpath(candidate))
                    if candidate.is_relative_to(root):
                        pending.append(candidate)
    return found


def missing_inputs(root):
    registered = {line.strip() for line in (root / REGISTRY).read_text().splitlines()
                  if line.strip() and not line.lstrip().startswith("#")}
    return lane_inputs(root) - registered


class ObserverRegistryCoverage(unittest.TestCase):
    def fixture(self):
        temporary = tempfile.TemporaryDirectory(prefix="observer-inputs-")
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        for name in lane_inputs(ROOT) | {REGISTRY}:
            dest = root / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / name, dest)
        return root

    def test_current_registry_covers_derived_lane_inputs(self):
        self.assertEqual(missing_inputs(ROOT), set())
        self.assertIn("SheepShaver/tools/diagnostics/lane_source_model.py", lane_inputs(ROOT))

    def test_removing_each_required_registry_entry_fails(self):
        root = self.fixture()
        registry = root / REGISTRY
        original = registry.read_text()
        for name in sorted(lane_inputs(root)):
            with self.subTest(input=name):
                registry.write_text("\n".join(line for line in original.splitlines() if line != name))
                self.assertEqual(missing_inputs(root), {name})

    def test_new_transitive_import_requires_registration(self):
        root = self.fixture()
        model = root / "SheepShaver/tools/diagnostics/lane_source_model.py"
        model.write_text(model.read_text() + "\nimport new_lane_helper\n")
        helper = model.with_name("new_lane_helper.py")
        helper.write_text("from nested_lane_helper import marker\n")
        helper.with_name("nested_lane_helper.py").write_text("marker = 1\n")
        self.assertEqual(missing_inputs(root), {
            "SheepShaver/tools/diagnostics/new_lane_helper.py", "SheepShaver/tools/diagnostics/nested_lane_helper.py"})

    def test_new_static_data_input_requires_registration(self):
        root = self.fixture()
        audit = root / ENTRY_POINTS[0]
        audit.write_text(audit.read_text() + '\nEXTRA = os.path.join(os.path.dirname(os.path.realpath(__file__)), "new-lane-data.json")\n')
        audit.with_name("new-lane-data.json").write_text("{}\n")
        self.assertEqual(missing_inputs(root), {"SheepShaver/tools/diagnostics/new-lane-data.json"})

    def test_deleted_static_input_is_not_silently_ignored(self):
        root = self.fixture()
        (root / "SheepShaver/tools/diagnostics/lane-visibility-ratchet.json").unlink()
        with self.assertRaisesRegex(ValueError, "derived lane input missing"):
            missing_inputs(root)

    def selector_fixture(self):
        root = self.fixture()
        shutil.copy2(ROOT / "tools/gates.sh", root / "tools/gates.sh")
        entries = {line for line in (root / REGISTRY).read_text().splitlines()
                   if line and not line.startswith("#")}
        # Keep the controls tracked even if a registry entry is removed, so
        # the selector sees the same kind of edit as it would in the real tree.
        for name in sorted(entries.union(CPP_CONTROLS, DISK_REPAIR_TOOL_CONTROLS)):
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch(exist_ok=True)
        for args in (("init", "-q"), ("config", "user.email", "fixture@example.invalid"),
                     ("config", "user.name", "Fixture"), ("add", "."),
                     ("commit", "-qm", "fixture"),
                     ("update-ref", "refs/remotes/origin/main", "HEAD")):
            subprocess.run(["git", *args], cwd=root, check=True, capture_output=True, timeout=60)
        return root

    def select(self, root, command, status):
        result = subprocess.run(["bash", "-c", 'source "$1"; ' + command,
                                 "fixture", str(root / "tools/gates.sh")],
                                cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"},
                                capture_output=True, text=True, check=False, timeout=120)
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        return result.stdout

    def test_real_selectors_keep_lane_dependency_and_tools_routes_distinct(self):
        root = self.selector_fixture()
        unrelated = root / "SheepShaver/tools/unrelated_tool.py"
        unrelated.write_text("pass\n")
        self.select(root, "gates_tools_scope", 0)
        self.select(root, "gates_task_observer_scope", 1)
        unrelated.unlink()
        model = root / "SheepShaver/tools/diagnostics/lane_source_model.py"
        model.write_text(model.read_text() + "\n# changed lane dependency\n")
        self.assertIn("lane_source_model.py", self.select(root, "gates_tools_scope", 3))
        self.select(root, "gates_task_observer_scope", 0)

    def test_registered_reader_and_fixture_changes_require_task_observer(self):
        # Each path gets its own copy of one clean baseline repository, so no Git
        # restore step can hide a failed selector assertion and no path sees another
        # path's edit. Building that baseline again for every path, one path at a time,
        # made this one test 26 s of the 30 s runner inventory in every observer gate.
        baseline = self.selector_fixture()
        names = (*CPP_CONTROLS, *DISK_REPAIR_TOOL_CONTROLS)

        def check(name):
            with tempfile.TemporaryDirectory(prefix="observer-path-") as tmp:
                root = Path(tmp) / "repo"
                shutil.copytree(baseline, root, symlinks=True)
                with (root / name).open("a") as source:
                    source.write("\n")
                return [self.select(root, command, status) for command, status in (
                    ("gates_task_observer_scope", 0),
                    ("gates_task_requires_observer task", 2),
                    ("gates_observer_select_mode fast", 0))]

        with ThreadPoolExecutor(max_workers=4) as pool:
            pending = {name: pool.submit(check, name) for name in names}
        for name in names:
            with self.subTest(path=name):
                if name in CPP_CONTROLS:
                    self.assertTrue((ROOT / name).is_file())
                scope, required, mode = pending[name].result()
                self.assertEqual(scope, name + "\n")
                self.assertIn("tools/gates.sh task-observer", required)
                self.assertIn("FAST (ordinary observer surface", mode)

    def test_unrelated_and_similarly_named_cpp_changes_do_not_select_observer(self):
        root = self.selector_fixture()
        for name in (
            "SheepShaver/src/machine/tests/test_disk_prime_boundary.cpp",
            "SheepShaver/src/machine/ns_dispatch_observe.h",
        ):
            with self.subTest(path=name):
                path = root / name
                path.write_text("// unregistered C++ input\n")
                self.assertEqual(self.select(root, "gates_task_observer_scope", 1), "")
                path.unlink()

    def test_registry_entry_removal_still_requires_full_observer_route(self):
        root = self.selector_fixture()
        registry = root / REGISTRY
        # A registration can disappear from the data without hiding the policy edit.
        name = "SheepShaver/src/Unix/rpc.h"
        lines = registry.read_text().splitlines(keepends=True)
        lines.remove(name + "\n")
        registry.write_text("".join(lines))
        self.assertEqual(self.select(root, "gates_task_observer_scope", 0), REGISTRY + "\n")
        self.assertIn("tools/gates.sh task-observer",
                      self.select(root, "gates_task_requires_observer task", 2))
        self.assertEqual(self.select(root, "gates_observer_select_mode fast", 0),
                         f"observer mode: FULL (policy surface changed: {REGISTRY})\n")

    def test_unrelated_tool_and_cpp_fixture_are_not_lane_inputs(self):
        root = self.fixture()
        (root / "SheepShaver/tools/unrelated_tool.py").write_text("pass\n")
        (root / "SheepShaver/tools/unrelated-test.cpp").write_text("int main() {}\n")
        self.assertEqual(lane_inputs(root), lane_inputs(ROOT))
        self.assertEqual(missing_inputs(root), set())


if __name__ == "__main__":
    unittest.main(verbosity=2)
