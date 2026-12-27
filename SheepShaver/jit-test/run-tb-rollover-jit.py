#!/usr/bin/env python3
"""Issue #205 Section 1: Generated PPC code timebase rollover (upper/lower/upper retry).

Drives real generated PPC code (`mftbu` / `mftb` / `mftbu` + `cmpw` / `bne-` retry loop)
across synthetic 32-bit lower-word rollovers (`0xFFFFFFFF -> 0x00000000` and
`0xFFFFFFFE -> 0x00000000` with upper word incrementing) through the AArch64 JIT
and `VirtClock`, across:
  - native JIT with contiguous coalescing enabled (`NS_JIT_MFTB=1 NS_JIT_MFTB_PAIR=1`),
  - native JIT with coalescing disabled (`NS_JIT_MFTB=1 NS_JIT_MFTB_PAIR=0`),
  - interpreter-bridged `execute_mftbr` (`NS_JIT_MFTB=0`).

Also runs explicit negative controls / mutant kills:
  - `broken-retry`: replaces `bne-` with `nop` (accepts torn `(old_hi, new_lo)` pair)
  - `stale-high-word`: returns stale TBU on second `mftbu` (hides wrap behind equal uppers)
  - `non-monotonic-tb`: clock jumps backward on retry (violates monotonic sequence)
"""

from __future__ import annotations

import argparse
import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_BIN = HERE.parent / "src/Unix/SheepShaver"

CASES = (
    "separate-wrap-ffffffff",
    "separate-wrap-fffffffe",
    "contiguous-triple-rollover",
    "monotonic-sequence-across-wrap",
)


def run_arm(binary: Path, prefs: Path, home: Path, extra_env: dict[str, str]) -> tuple[int, str]:
    env = {
        k: v
        for k, v in os.environ.items()
        if not k.startswith("NS_") and not k.startswith("JIT_SELFTEST_")
    }
    env.update(
        HOME=str(home),
        SDL_VIDEODRIVER="dummy",
        NS_MACHINE="newworld",
        NS_TEST_HEX="60000000",
        NS_TEST_DUMP="1",
        NS_TEST_JIT="1",
        NS_TEST_JIT_CONTENT_REUSE="1",
        JIT_SELFTEST_TB_ROLLOVER_ONLY="1",
    )
    env.update(extra_env)
    proc = subprocess.run(
        [str(binary), "--config", str(prefs)],
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", type=Path, default=DEFAULT_BIN)
    args = ap.parse_args()

    if platform.machine() not in ("arm64", "aarch64"):
        print("tb-rollover-jit: SKIP (requires native arm64)")
        return 0

    binary = args.binary.resolve()
    if not binary.is_file():
        print(f"tb-rollover-jit: FAIL missing binary {binary}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="tb-rollover-jit-") as tmp:
        out = Path(tmp)
        prefs = out / "private.prefs"
        prefs.write_text(
            "nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n"
        )
        home = out / "home"
        home.mkdir()

        arms = (
            ("native-pair-on",  {"NS_JIT_MFTB": "1", "NS_JIT_MFTB_PAIR": "1"}, "mftb_native=1 mftb_pair=1"),
            ("native-pair-off", {"NS_JIT_MFTB": "1", "NS_JIT_MFTB_PAIR": "0"}, "mftb_native=1 mftb_pair=0"),
            ("interp-bridge",   {"NS_JIT_MFTB": "0", "NS_JIT_MFTB_PAIR": "0"}, "mftb_native=0 mftb_pair=0"),
        )
        for name, extra, want_banner in arms:
            rc, log = run_arm(binary, prefs, home, extra)
            ok = (
                rc == 0
                and f"[JIT-TB-ROLLOVER-SELFTEST] PASS ({want_banner})" in log
                and "[JIT-CONTENT-REUSE-SELFTEST] PASS" in log
                and "GPR3=00000001" in log
                and all(f"[JIT-TB-ROLLOVER-SELFTEST] case={c} PASS" in log for c in CASES)
            )
            if not ok:
                print(f"tb-rollover-jit: FAIL arm={name} rc={rc}", file=sys.stderr)
                for line in log.splitlines():
                    if "TB-ROLLOVER" in line or "CONTENT-REUSE" in line or "FAIL" in line:
                        print("  " + line, file=sys.stderr)
                return 1
            print(f"tb-rollover-jit arm={name}: PASS ({len(CASES)} cases, {want_banner})")

        mutants = (
            ("broken-retry",     "FAIL reason=tb-rollover:separate-wrap-ffffffff"),
            ("stale-high-word",  "FAIL reason=tb-rollover:separate-wrap-ffffffff"),
            ("non-monotonic-tb", "FAIL reason=tb-rollover:monotonic-sequence-across-wrap"),
        )
        for mut_name, expect_reason in mutants:
            rc, log = run_arm(
                binary,
                prefs,
                home,
                {
                    "NS_JIT_MFTB": "1",
                    "NS_JIT_MFTB_PAIR": "1",
                    "JIT_SELFTEST_TB_ROLLOVER_MUTANT": mut_name,
                },
            )
            killed = (
                rc == 0
                and f"[JIT-TB-ROLLOVER-SELFTEST] {expect_reason}" in log
                and "[JIT-CONTENT-REUSE-SELFTEST] FAIL" in log
                and "GPR3=00000000" in log
            )
            if not killed:
                print(f"tb-rollover-jit mutant={mut_name}: NOT KILLED rc={rc}", file=sys.stderr)
                for line in log.splitlines():
                    if "TB-ROLLOVER" in line or "CONTENT-REUSE" in line or "FAIL" in line:
                        print("  " + line, file=sys.stderr)
                return 1
            print(f"tb-rollover-jit mutant={mut_name}: KILLED ({expect_reason})")

    print(f"TB-ROLLOVER-JIT PASS: arms=3 cases={len(CASES)} mutants_killed=3")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
