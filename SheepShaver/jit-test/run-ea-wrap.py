#!/usr/bin/env python3
"""Offline #3730 verification runner: 32-bit guest EA wrap past 2^32.

Runs NS_TEST_JIT_EA_WRAP against the built SheepShaver binary with real
NATMEM_OFFSET low/high backing and a PROT_NONE guard wall at 0x400100000000.
On failure or host signal (pre-fix red state), also censuses every named
subcase individually so exact crashing vs mismatching forms are reported.
"""

from __future__ import annotations

import argparse
import os
import re
import signal
import subprocess
import sys


def _sig_label(rc: int) -> str:
    if rc >= 0:
        return f"rc={rc}"
    sig = -rc
    try:
        name = signal.Signals(sig).name
    except ValueError:
        name = f"SIG{sig}"
    return f"signal={name}({sig})"


def _run_fixture(binary: str, value: str, timeout: int = 30,
                 *, g4_guard: bool = False) -> subprocess.CompletedProcess[str]:
    # Competing fixtures can select a different RAM base.
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_TEST_")}
    # le1_stswx deliberately enters a compiled block with LE already set.
    # This bypasses the dispatcher and fetch. Keep the original slow-exit,
    # PC and untouched-frame assertions under the pre-fetch stop policy.
    if g4_guard:
        env.pop("NS_PPC_LE_MODEL", None)
        env["NS_CPU_MODEL"] = "g4"
    else:
        env["NS_PPC_LE_MODEL"] = "stop"
    env["NS_TEST_HEX"] = "60000000"
    env["NS_TEST_JIT"] = "1"
    env["NS_TEST_JIT_EA_WRAP"] = value
    return subprocess.run(
        [binary],
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", default="src/Unix/SheepShaver")
    ap.add_argument("--census-on-pass", action="store_true",
                    help="Also list and verify individual cases when batch passes.")
    args = ap.parse_args()

    batch = _run_fixture(args.binary, "all")
    combined = batch.stdout + batch.stderr
    m_pass = re.search(r"\[JIT-EA-WRAP\]\s+PASS\s+passed=(\d+)\s+failed=0\s+total=(\d+)", combined)
    m_self = re.search(r"\[JIT-EA-WRAP-SELFTEST\]\s+PASS", combined)

    if (batch.returncode == 0 and m_pass and m_self
            and int(m_pass.group(1)) == int(m_pass.group(2)) >= 107):
        # Under the G4 default that same synthetic entry must reach the
        # unfetched-data guard. A generic signal is never sufficient proof.
        guard = _run_fixture(args.binary, "lswx_xlate", g4_guard=True)
        marker = ("[PPC-LE] STOP reason=le-data-access-without-le-fetch model=munge "
                  "pc=10240000 op=00000000 msr=00000031 ea=10310020")
        if guard.returncode != -signal.SIGABRT or marker not in guard.stderr.splitlines():
            print(f"test-jit-ea-wrap: FAIL le1_stswx guard ({_sig_label(guard.returncode)})",
                  file=sys.stderr)
            return 1
        print("test-jit-ea-wrap: G4 rejected unfetched le1_stswx as expected")
        print(f"test-jit-ea-wrap: PASS ({m_pass.group(1)}/{m_pass.group(2)} cases)")
        if args.census_on_pass:
            lst = _run_fixture(args.binary, "list")
            cases = re.findall(r"\[JIT-EA-WRAP\]\s+case=(\S+)", lst.stdout + lst.stderr)
            print(f"test-jit-ea-wrap: listed {len(cases)} cases")
        return 0

    print(f"test-jit-ea-wrap: FAIL ({_sig_label(batch.returncode)})", file=sys.stderr)
    if combined.strip():
        print("--- batch output ---", file=sys.stderr)
        print(combined.strip(), file=sys.stderr)

    lst = _run_fixture(args.binary, "list")
    cases = re.findall(r"\[JIT-EA-WRAP\]\s+case=(\S+)", lst.stdout + lst.stderr)
    if cases:
        print(f"--- per-case census ({len(cases)} cases) ---", file=sys.stderr)
        n_crash = n_fail = n_ok = 0
        for cname in cases:
            res = _run_fixture(args.binary, cname, timeout=10)
            out = (res.stdout + res.stderr).strip()
            if res.returncode < 0:
                n_crash += 1
                print(f"  CRASH {cname}: {_sig_label(res.returncode)}", file=sys.stderr)
            elif res.returncode != 0 or "[JIT-EA-WRAP-SELFTEST] PASS" not in out:
                n_fail += 1
                reason = ""
                m = re.search(r"\[JIT-EA-WRAP\]\s+FAIL\s+(.*)", out)
                if m:
                    reason = " " + m.group(1)
                print(f"  FAIL  {cname}: rc={res.returncode}{reason}", file=sys.stderr)
            else:
                n_ok += 1
        print(f"census summary: crash={n_crash} fail={n_fail} pass={n_ok} total={len(cases)}",
              file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
