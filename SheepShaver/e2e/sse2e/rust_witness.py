"""Cargo test selection shared by the W3 runner and portable offline controls."""

from pathlib import Path
import re
import subprocess


def run_rust_witness(repo: Path, name: str) -> int:
    proc = subprocess.run(
        ["cargo", "test", "--workspace", "--locked", name, "--", "--exact", "--test-threads=1"],
        cwd=repo / "SheepStation" / "src-tauri",
        capture_output=True,
        text=True,
        timeout=180,
    )
    # Each workspace target prints its own summary, including targets with zero matches.
    # Require exactly one pass so a stale selector or duplicate harness cannot qualify.
    passed = sum(map(int, re.findall(r"^test result: ok\. (\d+) passed;", proc.stdout, re.M)))
    if proc.returncode != 0 or passed != 1:
        raise RuntimeError(
            f"Rust test {name} expected one pass, got {passed} (rc={proc.returncode}):\n"
            f"{proc.stdout}\n{proc.stderr}"
        )
    return passed
