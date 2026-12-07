#!/usr/bin/env python3
"""Foreign-CWD and root-resolution controls for add/sub selected-NaN tests."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
RUNNER = HERE / "run-addsub-nan-fourlane.py"

with tempfile.TemporaryDirectory(prefix="addsub-nan-foreign-cwd-") as cwd:
    good = subprocess.run([sys.executable, str(RUNNER)], cwd=cwd, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    if good.returncode or "ADDSUB-NAN summary runs=32 failures=0" not in good.stdout:
        raise SystemExit("foreign-CWD control failed:\n" + good.stdout[-4000:])

    env = os.environ.copy()
    env["NS_ADDSUB_NAN_TEST_ROOT"] = cwd
    bad = subprocess.run([sys.executable, str(RUNNER)], cwd=cwd, env=env, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
    if bad.returncode == 0 or "ADDSUB-NAN ROOT INVALID" not in bad.stdout:
        raise SystemExit("root-resolution mutant was accepted:\n" + bad.stdout[-4000:])

print("ADDSUB-NAN foreign-cwd PASS; root-resolution mutant rejected PASS")
