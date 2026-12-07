#!/usr/bin/env python3
"""Local process-level E2E for the bounded phase-attempt runner (#1074)."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path


HERE = Path(__file__).resolve().parent
RUNNER = HERE / "run_phase_attempt.py"


def write_child(root: Path) -> Path:
    child = root / "fixture.py"
    child.write_text(
        "import json, os, pathlib, sys\n"
        "root = pathlib.Path(os.environ['NS_PHASE_ATTEMPT_ROOT'])\n"
        "mode = sys.argv[1]\n"
        "marker = root.parents[1] / 'fixture-calls'\n"
        "calls = int(marker.read_text()) if marker.exists() else 0\n"
        "marker.write_text(str(calls + 1))\n"
        "if mode == 'retry-pass' and calls == 0:\n"
        "    kind, changed, code = 'infrastructure', False, 8\n"
        "elif mode == 'product-fail':\n"
        "    kind, changed, code = 'product', True, 9\n"
        "else:\n"
        "    kind, changed, code = 'product', True, 0\n"
        "result = {'schema': 1, 'attempt_id': os.environ['NS_PHASE_ATTEMPT_ID'], "
        "'failure_class': kind, 'changed_phase_started': changed, 'detail': mode}\n"
        "if kind == 'infrastructure': result['infrastructure_control'] = "
        "{'name': 'fixture-preflight', 'observed': True, 'changed_phase_absent': True}\n"
        "(root / 'phase-result.json').write_text(json.dumps(result))\n"
        "sys.exit(code)\n"
    )
    return child


def lane(base: Path, child: Path, mode: str, expected_exit: int,
         expected_verdicts: list[str]) -> None:
    run_root = base / mode
    completed = subprocess.run(
        [sys.executable, str(RUNNER), "--phase", mode, "--run-root", str(run_root),
         "--", sys.executable, str(child), mode], text=True, capture_output=True)
    if completed.returncode != expected_exit:
        raise AssertionError(f"{mode}: exit {completed.returncode}\n{completed.stdout}\n{completed.stderr}")
    summary = json.loads((run_root / "attempt-index.json").read_text())
    verdicts = [attempt["verdict"] for attempt in summary["attempts"]]
    if verdicts != expected_verdicts:
        raise AssertionError(f"{mode}: {verdicts} != {expected_verdicts}")
    for attempt in summary["attempts"]:
        receipt = Path(attempt["root"]) / "artifacts/phase-receipt.jsonl"
        events = [json.loads(line)["event"] for line in receipt.read_text().splitlines()]
        if events[-2:] != ["terminal", "retry-decision"]:
            raise AssertionError(f"{mode}: incomplete receipt {events}")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="phase-attempt-e2e-") as temporary:
        base = Path(temporary)
        child = write_child(base)
        lane(base, child, "pass", 0, ["PASS"])
        lane(base, child, "retry-pass", 0, ["INCONCLUSIVE", "PASS"])
        lane(base, child, "product-fail", 3, ["FAIL"])
    print("phase-attempt local E2E: PASS (pass, one bounded infrastructure retry, product fail)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
