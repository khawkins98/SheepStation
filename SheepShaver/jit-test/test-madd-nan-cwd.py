#!/usr/bin/env python3
"""Foreign-CWD and root-resolution controls for the selected-NaN matrix."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
RUNNER = HERE / "run-madd-nan-fourlane.py"

with tempfile.TemporaryDirectory(prefix="madd-nan-foreign-cwd-") as cwd:
    good = subprocess.run([sys.executable, str(RUNNER)], cwd=cwd, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    if good.returncode or "MADD-NAN summary runs=640 failures=0" not in good.stdout:
        raise SystemExit("foreign-CWD control failed:\n" + good.stdout[-4000:])
    if os.environ.get("NS_MADD_NAN_CWD_TRACE") == "1":
        print("=== FOREIGN-CWD POSITIVE RAW ===")
        print(good.stdout, end="" if good.stdout.endswith("\n") else "\n")

    env = os.environ.copy()
    env["NS_MADD_NAN_TEST_ROOT"] = cwd
    bad = subprocess.run([sys.executable, str(RUNNER)], cwd=cwd, env=env, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
    if bad.returncode == 0 or "MADD-NAN ROOT INVALID" not in bad.stdout:
        raise SystemExit("root-resolution mutant was accepted:\n" + bad.stdout[-4000:])
    if os.environ.get("NS_MADD_NAN_CWD_TRACE") == "1":
        print("=== ROOT-RESOLUTION MUTANT RAW ===")
        print(bad.stdout, end="" if bad.stdout.endswith("\n") else "\n")

print("MADD-NAN foreign-cwd PASS; root-resolution mutant rejected PASS")
