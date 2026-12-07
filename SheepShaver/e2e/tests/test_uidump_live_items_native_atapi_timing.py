"""Offline tests for #1046's explicit, documented, behavior-preserving timing knobs.

An earlier draft of run_uidump_live_items.py used three separate runner-only monkeypatches to
widen hardcoded timeouts inside run_native_atapi_install.py/run_siliconsheep_install.py. Per
review that shape doesn't hold up (three stacked patches; an un-overridable hard timeout is not
agent-automatable either way). Both modules now expose these as env-overridable module-level
constants (and one function default parameter) with UNCHANGED defaults -- a real, behavior-
preserving upstream parameterization. run_uidump_live_items.py sets its own overrides via
`os.environ.setdefault(...)` BEFORE importing either module, because both read these via
`os.environ.get(...)` exactly once, at import time -- setting them any later (or importing the
target modules earlier, e.g. from another test file already loaded in this same pytest process)
has no effect on the already-bound values. That import-order sensitivity is exactly why the
override-propagation tests below run in a FRESH subprocess rather than asserting against whatever
copy of the module happens to already be cached in THIS test process's `sys.modules` -- a fresh
process is also the faithful model of how this runner is actually invoked (`python
run_uidump_live_items.py`, always a new process).
"""
import ast
import pathlib
import subprocess
import sys
import threading

import run_native_atapi_install
import run_uidump_live_items as live


def test_native_atapi_env_overrides_cover_all_four_known_knobs():
    assert set(live.NATIVE_ATAPI_ENV_OVERRIDES) == {
        "NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT",
        "NS_E2E_NATIVE_ATAPI_SYSV_TIMEOUT",
        "NS_E2E_NATIVE_ATAPI_SNAPSHOT_TIMEOUT",
        "NS_E2E_INSTALLER_COPY_TIMEOUT",
    }


def _fresh_process_constant(env: dict[str, str], expression: str) -> str:
    """Run `expression` in a brand-new Python process (given `env`) and return its printed
    result -- the faithful way to test "what does importing this module fresh, with these env
    vars already set, actually produce," since module caching makes that unobservable from
    within an already-running test process that may have imported the same module earlier."""
    result = subprocess.run(
        [sys.executable, "-c", expression], cwd=str(pathlib.Path(__file__).resolve().parents[1]),
        env=env, capture_output=True, text=True, timeout=15.0,
    )
    assert result.returncode == 0, result.stderr
    return result.stdout.strip()


def test_running_run_uidump_live_items_as_the_entry_point_sets_all_constants():
    """The real invocation shape: `python run_uidump_live_items.py` runs the module with
    `__name__ == "__main__"`, which is exactly what gates the env-var setdefault block -- a plain
    `import run_uidump_live_items` (e.g. from a test file) must NOT trigger it (see the next
    test), since that would leak these vars into whatever process imported it. `runpy.run_path`
    with `run_name="__main__"` reproduces the real entry-point condition; `--help` makes argparse
    raise SystemExit(0) before main() ever launches anything, so this never actually starts a
    journey -- it only proves the module-level ordering/gating, then inspects the real
    already-imported `run_native_atapi_install`/`run_siliconsheep_install` from `sys.modules`."""
    import os
    env = {**os.environ}
    for key in live.NATIVE_ATAPI_ENV_OVERRIDES:
        env.pop(key, None)   # start from "caller set nothing" -- our own setdefault must apply
    out = _fresh_process_constant(env, (
        "import sys, runpy\n"
        "sys.argv = ['run_uidump_live_items.py', '--help']\n"
        "try:\n"
        "    runpy.run_path('run_uidump_live_items.py', run_name='__main__')\n"
        "except SystemExit:\n"
        "    pass\n"
        "n = sys.modules['run_native_atapi_install']\n"
        "s = sys.modules['run_siliconsheep_install']\n"
        "print(n.INSTALLER_BOOT_TIMEOUT, n.SYSV_WAIT_TIMEOUT, n.SNAPSHOT_TIMEOUT, s.INSTALLER_COPY_TIMEOUT)\n"
    ))
    assert out.splitlines()[-1] == "3600 450.0 60.0 3000.0"


def test_importing_the_target_module_first_leaves_the_original_defaults(tmp_path):
    """The converse: if something imports run_native_atapi_install BEFORE run_uidump_live_items
    ever runs (exactly what happened inside this test SUITE's own process, across test files --
    the reason this test itself lives in a subprocess), the ORIGINAL hardcoded defaults apply.
    This is expected and correct, not a bug: run_uidump_live_items.py's guarantee only covers
    processes where it is the entry point / first thing imported."""
    import os
    env = {**os.environ}
    for key in live.NATIVE_ATAPI_ENV_OVERRIDES:
        env.pop(key, None)
    out = _fresh_process_constant(env, (
        "import run_native_atapi_install as n\n"
        "print(n.INSTALLER_BOOT_TIMEOUT, n.SYSV_WAIT_TIMEOUT, n.SNAPSHOT_TIMEOUT)\n"
    ))
    assert out == "1200 150.0 5.0"


def test_an_explicit_caller_override_still_wins_over_our_setdefault(tmp_path):
    """`os.environ.setdefault` (not a plain assignment) so a caller who explicitly sets one of
    these four vars before running this script keeps their own value. Uses the same
    `runpy.run_path(run_name="__main__")` + `--help` technique as the entry-point test above."""
    import os
    env = {**os.environ, "NS_E2E_NATIVE_ATAPI_INSTALLER_BOOT_TIMEOUT": "42"}
    out = _fresh_process_constant(env, (
        "import sys, runpy\n"
        "sys.argv = ['run_uidump_live_items.py', '--help']\n"
        "try:\n"
        "    runpy.run_path('run_uidump_live_items.py', run_name='__main__')\n"
        "except SystemExit:\n"
        "    pass\n"
        "print(sys.modules['run_native_atapi_install'].INSTALLER_BOOT_TIMEOUT)\n"
    ))
    assert out.splitlines()[-1] == "42"


def _default_literals(module_path: pathlib.Path, names: set[str]) -> dict[str, str]:
    """Statically extract the fallback default string literal from each
    `NAME = int_or_float(os.environ.get("...", "<default>"))` assignment -- proves the ORIGINAL
    hardcoded value is unchanged without needing any import/env-var machinery at all."""
    tree = ast.parse(module_path.read_text())
    found: dict[str, str] = {}
    for node in ast.walk(tree):
        if (isinstance(node, ast.Assign) and len(node.targets) == 1
                and isinstance(node.targets[0], ast.Name) and node.targets[0].id in names):
            call = node.value
            assert isinstance(call, ast.Call), f"{node.targets[0].id} is not a call expression"
            found[node.targets[0].id] = call.args[0].args[1].value
    return found


def test_run_native_atapi_install_default_literals_unchanged():
    path = pathlib.Path(run_native_atapi_install.__file__)
    assert _default_literals(path, {"INSTALLER_BOOT_TIMEOUT", "SYSV_WAIT_TIMEOUT",
                                    "SNAPSHOT_TIMEOUT"}) == {
        "INSTALLER_BOOT_TIMEOUT": "1200",
        "SYSV_WAIT_TIMEOUT": "150.0",
        "SNAPSHOT_TIMEOUT": "5.0",
    }


def test_run_siliconsheep_install_default_literal_unchanged():
    import run_siliconsheep_install
    path = pathlib.Path(run_siliconsheep_install.__file__)
    assert _default_literals(path, {"INSTALLER_COPY_TIMEOUT"}) == {"INSTALLER_COPY_TIMEOUT": "900.0"}


def test_launch_and_drive_installer_defaults_are_bound_to_the_named_constants():
    """Structural check (no import-order sensitivity): `launch`'s and `drive_installer`'s
    `timeout` parameter default must be the NAME of the module constant, not a re-hardcoded
    literal -- otherwise setting the env var would change the constant but not what these
    functions actually default to."""
    import run_siliconsheep_install
    launch_src = ast.parse(pathlib.Path(run_native_atapi_install.__file__).read_text())
    drive_src = ast.parse(pathlib.Path(run_siliconsheep_install.__file__).read_text())

    def default_name(tree, func_name, param_name):
        for node in ast.walk(tree):
            if isinstance(node, ast.FunctionDef) and node.name == func_name:
                args = node.args
                # Positional/positional-or-keyword params: defaults right-align to the tail.
                positional = args.posonlyargs + args.args
                pos_defaults = ([None] * (len(positional) - len(args.defaults))
                                + list(args.defaults))
                for p, d in zip(positional, pos_defaults):
                    if p.arg == param_name and d is not None:
                        return d.id if isinstance(d, ast.Name) else None
                # Keyword-only params: kw_defaults is already aligned 1:1 with kwonlyargs.
                for p, d in zip(args.kwonlyargs, args.kw_defaults):
                    if p.arg == param_name and d is not None:
                        return d.id if isinstance(d, ast.Name) else None
        return None

    assert default_name(launch_src, "launch", "timeout") == "INSTALLER_BOOT_TIMEOUT"
    assert default_name(drive_src, "drive_installer", "timeout") == "INSTALLER_COPY_TIMEOUT"


def test_target_disk_size_reports_allocated_bytes(tmp_path):
    f = tmp_path / "target.dsk"
    f.write_bytes(b"x" * 4096)
    size = live._target_disk_size(tmp_path)
    assert size is not None and size > 0


def test_target_disk_size_none_when_missing(tmp_path):
    assert live._target_disk_size(tmp_path) is None


def test_monitor_copy_progress_logs_and_stops_on_event(tmp_path, monkeypatch):
    logged = []
    monkeypatch.setattr(live, "log", lambda msg: logged.append(msg))
    (tmp_path / "target.dsk").write_bytes(b"x" * 4096)

    stop_event = threading.Event()
    thread = threading.Thread(target=live._monitor_copy_progress,
                              args=(tmp_path, stop_event), kwargs={"interval": 0.05})
    thread.start()
    stop_event.wait(0.2)   # let a couple of poll cycles happen
    stop_event.set()
    thread.join(timeout=2.0)

    assert not thread.is_alive()
    assert any("monitoring" in m for m in logged)
    assert any("allocated=" in m for m in logged)
