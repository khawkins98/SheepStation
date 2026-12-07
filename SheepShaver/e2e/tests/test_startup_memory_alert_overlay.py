"""#2096: packaged 9.2.2 lanes acknowledge the failed-VM startup alerts instead of timing out."""
from __future__ import annotations

import ast
from pathlib import Path

from sse2e import siliconsheep

HERE = Path(__file__).resolve().parents[1]
RUNNERS = ("run_siliconsheep_import.py", "run_siliconsheep_optical.py",
           "run_siliconsheep_shared_folder.py", "run_siliconsheep_exchange_disk.py",
           "run_software_stage.py")


def test_overlay_arms_the_existing_emulator_matcher():
    assert siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY == {"NS_M18_AUTO_OK_EXT_DIALOG": "1"}


def _launch_overlay_dicts(source: str):
    for node in ast.walk(ast.parse(source)):
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)
                and node.func.attr == "launch" and len(node.args) == 2
                and isinstance(node.args[1], ast.Dict)):
            yield node.args[1]


def test_every_packaged_lane_launch_merges_the_overlay():
    for name in RUNNERS:
        dicts = list(_launch_overlay_dicts((HERE / name).read_text()))
        assert dicts, f"{name}: no adapter.launch(vm_id, {{...}}) call found"
        for d in dicts:
            spreads = [v for k, v in zip(d.keys, d.values) if k is None]
            assert any(ast.unparse(v) == "siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY"
                       for v in spreads), f"{name}: a launch omits the startup alert overlay"


def test_writable_volumes_default_boot_passes_the_overlay():
    source = (HERE / "run_writable_volumes.py").read_text()
    assert "*siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY.items()" in source
    import run_writable_volumes                     # the name must resolve at import time
    assert run_writable_volumes.siliconsheep.STARTUP_MEMORY_ALERT_OVERLAY
