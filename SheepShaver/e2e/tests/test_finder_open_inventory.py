"""Review new physical Open shortcuts against FINDER-AUTOMATION-INVENTORY.md (#289).

This is a lexical tripwire, not a proof of focus. Count even assignments and
keyword arguments, so moving a shortcut into a local variable doesn't hide it.
Dynamic menu shortcuts and runtime-built strings still need caller review.
"""
import ast
from collections import Counter
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[3]
OPEN = re.compile(r"(?:super|cmd|command|meta)[+-]o", re.I)


def python_sites(source):
    def visit(node, scope):
        if isinstance(node, (ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef)):
            scope = f"{scope}.{node.name}" if scope else node.name
        if isinstance(node, ast.Call):
            name = getattr(node.func, "attr", getattr(node.func, "id", None))
            if name == "finder_open":
                # Include wrappers even when they supply a pre-Open hook.
                # A hook may be conditional or omit the required focus check.
                yield f"{scope or '<module>'} (finder_open)"
        if isinstance(node, ast.Constant) and isinstance(node.value, str):
            if OPEN.fullmatch(node.value):
                yield scope or "<module>"
        for child in ast.iter_child_nodes(node):
            yield from visit(child, scope)

    return list(visit(ast.parse(source), ""))


def webview_sites(source):
    return re.findall(r"\bcommand\s*,\s*(?:0x1f|31)\b", source, re.I)


def inventory():
    names = subprocess.check_output(
        ["git", "grep", "-ilzE", "(super|cmd|command|meta)[+-]o|command|finder_open",
         "--", "SheepShaver/e2e/*.py", "SheepShaver/tools/*.py",
         "SheepStation/test/webview/*.ts"], cwd=ROOT,
    ).decode().split("\0")
    result = Counter()
    for name in filter(None, names):
        path = ROOT / name
        if "tests" in Path(name).parts or path.name.startswith("test_"):
            continue
        source = path.read_text(encoding="utf-8")
        if path.suffix == ".ts":
            for _ in webview_sites(source):
                result[name] += 1
        elif OPEN.search(source) or "finder_open" in source:
            for scope in python_sites(source):
                result[f"{name.removeprefix('SheepShaver/')}:{scope}"] += 1
    return result


# Each entry needs a disposition in the ledger. Remove entries when migrating.
REVIEWED = {
    "e2e/run_os93_guest_install.py:Desktop.open_setup_mode2 (finder_open)": 1,
    "e2e/run_unified_cd_stage2.py:_open_finder_sequence (finder_open)": 1,
    "e2e/sse2e/photoshop_finder.py:_open_finder_path (finder_open)": 1,
    "e2e/sse2e/uidump.py:_finder_open_reissuing (finder_open)": 1,
    "e2e/sse2e/uidump.py:finder_open_and_wait (finder_open)": 1,
    "SheepStation/test/webview/specs/smoke.spec.ts": 1,
    "e2e/run_apps_922.py:_open_app_from_finder": 1,
    "e2e/run_apps_922.py:_open_finder_path": 1,
    "e2e/run_bench_suite.py:photoshop_steps.open_image": 1,
    "e2e/run_net_fetch_922.py:launch_ie5": 1,
    "e2e/run_newworld_workload.py:_launch_via_journey": 1,
    "e2e/run_newworld_workload.py:_open_selected": 1,
    "e2e/run_photoshop_smoke.py:_run_smoke": 1,
    "e2e/sse2e/finder.py:_dispatch": 1,
    "e2e/sse2e/photoshop_finder.py:_open_app_from_finder": 1,
    "e2e/sse2e/photoshop_finder.py:_open_finder_path": 1,
    "e2e/sse2e/photoshop_finder.py:_open_private_unix": 1,
    "e2e/sse2e/photoshop_finder.py:_vmon_open_boot_volume": 2,
    "e2e/sse2e/photoshop_workload.py:_exercise_document": 1,
    "e2e/sse2e/photoshop_workload.py:_relaunch_to_first_ui": 1,
    "e2e/sse2e/uidump.py:finder_open": 1,
    "tools/diagnostics/ss-rage128ps-game-census.py:open_selected": 1,
}


def test_raw_open_inventory():
    observed = inventory()
    assert observed == Counter(REVIEWED), {
        "unreviewed": observed - Counter(REVIEWED),
        "retired": Counter(REVIEWED) - observed,
    }


def test_bypass_in_an_existing_function_is_counted():
    sites = python_sites("""
def launch(ui):
    ui.type_text("Wrong")
    ui.key("super-o")
    key = "SUPER-O"
    ui.key(key)
""")
    assert Counter(sites) - Counter(launch=1) == Counter(launch=1)
    assert len(webview_sites("sendSdl3KeyChord(vmId, [keys.command,\n 0x1F])")) == 1


def test_separate_application_shortcuts_and_physical_input_tests():
    sites = python_sites("""
def benchmark():
    def launch():
        driver.key("super-o")
    def open_image():
        driver.key("super-o")

def test_delivery():
    send(key="super-o")
""")
    reviewed = Counter({"benchmark.open_image": 1, "test_delivery": 1})
    assert Counter(sites) - reviewed == Counter({"benchmark.launch": 1})


def test_indirect_open_needs_review_even_when_a_callback_is_present():
    assert python_sites("uidump.finder_open(client, name)") == ["<module> (finder_open)"]
    assert python_sites("finder_open(ui, name, before_open=check)") == ["<module> (finder_open)"]
