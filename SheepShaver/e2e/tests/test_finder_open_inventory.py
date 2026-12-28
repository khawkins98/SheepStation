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
        ["git", "grep", "-ilzE", "(super|cmd|command|meta)[+-]o|command",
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
        elif OPEN.search(source):
            for scope in python_sites(source):
                result[f"{name.removeprefix('SheepShaver/')}:{scope}"] += 1
    return result


# Each entry needs a disposition in the ledger. Remove entries when migrating.
REVIEWED = {
    "SheepStation/test/webview/specs/smoke.spec.ts": 4,
    "e2e/run_apps_922.py:_open_app_from_finder": 1,
    "e2e/run_apps_922.py:_open_finder_path": 1,
    "e2e/run_bench_suite.py:cinebench_steps.launch": 1,
    "e2e/run_bench_suite.py:fractal_steps.launch": 1,
    "e2e/run_bench_suite.py:imovie_steps.launch": 1,
    "e2e/run_bench_suite.py:photoshop_steps.launch": 1,
    "e2e/run_bench_suite.py:photoshop_steps.open_image": 1,
    "e2e/run_bench_suite.py:speedometer_steps.launch": 1,
    "e2e/run_carbonlib_install.py:main": 4,
    "e2e/run_cinebench_ab.py:run_one": 3,
    "e2e/run_display_baseline.py:prepare_vm_off_seed": 1,
    "e2e/run_display_mode_matrix.py:launch_probe_interactive": 1,
    "e2e/run_fc_discover.py:main": 2,
    "e2e/run_host_opengl_pixel.py:run": 1,
    "e2e/run_input_ux_922.py:_launch_app_from_testout": 1,
    "e2e/run_native_gestures_922.py:_launch_probe": 1,
    "e2e/run_net_fetch_922.py:launch_ie5": 1,
    "e2e/run_net_vde_recovery_922.py:_launch_probe_from_finder": 1,
    "e2e/run_newworld_benchmark.py:launch_speedometer": 2,
    "e2e/run_newworld_workload.py:_launch_via_journey": 1,
    "e2e/run_newworld_workload.py:_open_finder_window": 1,
    "e2e/run_newworld_workload.py:_open_selected": 1,
    "e2e/run_photoshop_smoke.py:_run_smoke": 1,
    "e2e/run_powerbook_battery_check.py:_inspect_panels": 1,
    "e2e/run_printer_922.py:run": 1,
    "e2e/run_qd_accel_suite.py:prepare_symmetric_vm_off_seed": 1,
    "e2e/run_qd_dispatch_probe.py:launch_app_from_testout": 1,
    "e2e/run_quake3_demo.py:run": 1,
    "e2e/run_sheepssl_922.py:_launch_browser": 1,
    "e2e/run_sheepstation_hosted_opengl.py:run_cinebench_arm": 1,
    "e2e/run_sheepstation_hosted_opengl.py:run_disc_opengl_setup_boot": 1,
    "e2e/run_sheepstation_hosted_opengl.py:run_gltron_arm": 1,
    "e2e/run_sheepstation_hosted_opengl.py:run_mode_probe_arm": 1,
    "e2e/run_sheepstation_hosted_opengl.py:run_routine_guest_tools_update_boot": 1,
    "e2e/run_sheepstation_hosted_opengl.py:run_testout_app_boot": 1,
    "e2e/run_sheepstation_w3_qualification.py:_run_s5_disc_exchange_leg": 1,
    "e2e/run_sheepstation_w3_qualification.py:_run_s5_hosted_opengl_probe_leg": 1,
    "e2e/run_sheepstation_w3_qualification.py:_run_s5_rollback_standard_leg": 1,
    "e2e/sse2e/finder.py:open_app": 1,
    "e2e/sse2e/finder.py:open_item": 1,
    "e2e/sse2e/photoshop_finder.py:_open_app_from_finder": 1,
    "e2e/sse2e/photoshop_finder.py:_open_finder_path": 1,
    "e2e/sse2e/photoshop_finder.py:_open_private_unix": 1,
    "e2e/sse2e/photoshop_finder.py:_vmon_open_boot_volume": 2,
    "e2e/sse2e/photoshop_workload.py:_exercise_document": 1,
    "e2e/sse2e/photoshop_workload.py:_relaunch_to_first_ui": 1,
    "e2e/sse2e/scenario.py:run_workload": 2,
    "e2e/sse2e/uidump.py:finder_open": 1,
    "e2e/vde_guest_ui.py:main": 1,
    "tools/api-compat/run_gl_live_922.py:prepare_hosted_opengl_disk": 1,
    "tools/diagnostics/ss-rage128ps-game-census.py:open_selected": 1,
    "tools/guest-testbench/run_opengl_correctness_922.py:run_mode": 1,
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
