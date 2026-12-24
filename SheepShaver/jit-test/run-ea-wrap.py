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
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile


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


def _run_xlate_fault_wrap(binary: str, timeout: int = 30) -> bool:
    """Compile and run test-ea-wrap-xlate.cpp against production ppc-jit.o."""
    sheep_dir = Path(__file__).resolve().parent.parent
    src = sheep_dir / "jit-test/test-ea-wrap-xlate.cpp"
    if not src.is_file():
        print(f"test-jit-ea-wrap: FAIL missing {src}", file=sys.stderr)
        return False

    obj_dir = None
    for cand in (Path(binary).resolve().parent / "obj", sheep_dir / "src/Unix/obj"):
        if (cand / "ppc-jit.o").is_file():
            obj_dir = cand
            break
    if obj_dir is None:
        print("test-jit-ea-wrap: FAIL missing obj/ppc-jit.o for xlate wrap harness", file=sys.stderr)
        return False

    cxx = shutil.which("clang++") or shutil.which("g++")
    if not cxx:
        print("test-jit-ea-wrap: FAIL no C++ compiler (clang++/g++) found", file=sys.stderr)
        return False

    objs = [
        str(obj_dir / name)
        for name in (
            "ppc-jit.o",
            "ppc-jit-ra.o",
            "ppc-jit-fp-vec.o",
            "ppc-jit-mem.o",
            "ppc-jit-branches.o",
            "ppc-jit-alu.o",
            "ppc-jit-canonical.o",
            "edp_redirect.o",
            "mmio_bus.o",
            "a64_mmio_decode.o",
            "mmio_machfault.o",
            "vm_data_realm.o",
        )
    ]
    missing = [p for p in objs if not Path(p).is_file()]
    if missing:
        print(f"test-jit-ea-wrap: FAIL missing helper objects: {missing}", file=sys.stderr)
        return False

    with tempfile.TemporaryDirectory(prefix="ss-ea-wrap-xlate-") as tmpdir:
        exe = str(Path(tmpdir) / "test-ea-wrap-xlate")
        cmd = [
            cxx, "-std=c++11", "-g", "-O2",
            "-I", str(sheep_dir / "src/MacOSX"),
            "-I", str(sheep_dir / "src/kpx_cpu/include"),
            "-I", str(sheep_dir / "src/kpx_cpu/src"),
            "-DUSE_AARCH64_JIT",
            "-I", str(sheep_dir / "src/kpx_cpu/src/cpu/jit/aarch64"),
            "-DUSE_JIT",
            "-I", str(sheep_dir / "src/include"),
            "-I", str(sheep_dir / "src/Unix"),
            "-I", str(sheep_dir / "src/CrossPlatform"),
            "-DHAVE_CONFIG_H",
            "-DNS_MMIO_BACKPATCH",
            "-I", str(sheep_dir / "src/kpx_cpu"),
            str(src),
            *objs,
            "-lpthread",
            "-o", exe,
        ]
        comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        if comp.returncode != 0:
            print("test-jit-ea-wrap: FAIL compiling test-ea-wrap-xlate.cpp", file=sys.stderr)
            print(comp.stdout + comp.stderr, file=sys.stderr)
            return False

        variants = [
            ("default", {}),
            ("NS_JIT_XLATE_FAST_TIGHT=0", {"NS_JIT_XLATE_FAST_TIGHT": "0"}),
            ("NS_JIT_XLATE_HOT_COLD=0", {"NS_JIT_XLATE_HOT_COLD": "0"}),
            ("NS_JIT_XLATE_FAST_HIT=0", {"NS_JIT_XLATE_FAST_HIT": "0"}),
            ("NS_JIT_XLATE_COLD_FLUSH=0", {"NS_JIT_XLATE_COLD_FLUSH": "0"}),
        ]
        base_env = {k: v for k, v in os.environ.items() if not k.startswith("NS_TEST_")}
        for label, extra in variants:
            env = dict(base_env)
            env.update(extra)
            res = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=timeout)
            out = res.stdout + res.stderr
            if res.returncode != 0 or "[EA-WRAP-XLATE] ALL PASS" not in out:
                print(
                    f"test-jit-ea-wrap: FAIL xlate fault-wrap variant={label} "
                    f"({_sig_label(res.returncode)})",
                    file=sys.stderr,
                )
                print(out.strip(), file=sys.stderr)
                return False
    print(f"test-jit-ea-wrap: xlate fault-wrap PASS ({len(variants)} mode variants)")
    return True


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
        if not _run_xlate_fault_wrap(args.binary):
            return 1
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
