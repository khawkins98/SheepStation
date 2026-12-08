#!/usr/bin/env python3
"""Compare native vnmsubfp to the same instruction forced through its C++ handler."""

import os
from pathlib import Path
import re
import runpy
import subprocess


ROOT = Path(__file__).resolve().parents[1]
GEN = runpy.run_path(str(ROOT / "jit-test/gen-altivec-vectors.py"))
BIN = ROOT / "src/Unix/SheepShaver"
PREFS = ROOT / "e2e/config/test.prefs.template"
ONE = 0x3f800000
NEGZERO = 0x80000000
INF = 0x7f800000
QNAN = 0x7fc00000

# Independent literal expectations in both NJ modes. The selected-input NaN
# priority matrix is covered separately by run-madd-nan-fourlane.py.
CASES = (
    ("fused", (0x3f800001, 0x7f7fffff, ONE, NEGZERO),
     (ONE, 0x7f7fffff, ONE, 0), (0x3f7ffffe, 0x40000000, ONE, ONE),
     (0x28800000, 0xff7fffff, NEGZERO, 0), (0x28800000, 0xff7fffff, NEGZERO, 0)),
    ("invalid", (0, INF, INF, 0xffc00123), (ONE, INF, 0, 0x7f800456),
     (INF, ONE, ONE, ONE), (QNAN, QNAN, 0xff800000, 0xffc00123),
     (QNAN, QNAN, 0xff800000, 0xffc00123)),
    ("denormal", (1, 0, 0x00800000, 0x7f000000), (0x00800000, 0x80000001, 0, 0),
     (ONE, ONE, 0x3f000000, 0x80000001), (0x007fffff, 0x80000001, 0x80400000, 0x34800000),
     (0x00800000, NEGZERO, NEGZERO, 0)),
)


def load(reg, lanes):
    return GEN["load_bytes"](reg, list(bytes.fromhex("".join(f"{word:08x}" for word in lanes))))


def run(program, site, opcode, forced):
    env = {key: value for key, value in os.environ.items() if not key.startswith("NS_")}
    env.update(NS_TEST_JIT="1", NS_TEST_DUMP="1", NS_TEST_HEX=" ".join(map(GEN["H"], program)),
               NS_JIT_DEBUG_PC=f"{site:x}", NS_JIT_DUMP_ARM64=f"{site:x}",
               NS_WP3_BRIDGE_COUNTS="1")
    if forced:
        env["NS_JIT_SKIP_VAO"] = "47"
    result = subprocess.run([BIN, "--config", PREFS], env=env, cwd=ROOT, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
    log = result.stdout
    expected_source = f"JIT-DBG {site:08x}: source +0 op={opcode:08x}"
    emitted = re.search(rf"\[JIT-DUMP-ARM64\] ppc={site:08x}\.\.[^\n]*\n"
                        r"((?:  \+[^\n]*\n)+)", log)
    fused = emitted and "6ea0f823 4e22cc03 6ea0f863" in re.sub(
        r"\s*\+[0-9a-f]+:", "", emitted[1]).replace("\n", "")
    bridge = re.search(r"^\[WP3-BRIDGE\].* phase=opcode-test .* classes=(.*)$", log, re.M)
    hits = re.search(r"(?:^|,)vnmsubfp:(\d+)(?:,|$)", bridge[1]) if bridge else None
    fallback = f"FALLBACK->inline-interp at +0 op={opcode:08x}" in log
    dump = re.search(r"^REGDUMP:.*$", log, re.M)
    if (result.returncode or expected_source not in log or not emitted or not bridge or not dump
            or "reached_sentinel=1" not in log
            or bool(fused) != (not forced) or fallback != forced
            or (int(hits[1]) if hits else 0) != int(forced)):
        raise SystemExit(f"vnmsubfp dispatch failed (forced={forced})\n{log}")
    regs = dict(re.findall(r"GPR([5-9])=([0-9a-fA-F]+)", dump[0]))
    return tuple(int(regs[str(reg)], 16) for reg in range(5, 10))


for name, a, b, c, java, nonjava in CASES:
    for nj, expected in enumerate((java, nonjava)):
        for vd in (1, 2, 3, 4):
            program = GEN["nj_jit_entry"]((nj << 16) | 1) + load(1, a) + load(3, b) + load(4, c)
            program += [GEN["branch_rel"](4)]
            site = 0x10004000 + 4 * len(program)
            opcode = GEN["va"](vd, 1, 3, 4, 47)
            off = GEN["OFF"] + 0x20
            program += [opcode, GEN["mfvscr"](5), GEN["li"](3, off),
                        GEN["stvx"](5, 1, 3), GEN["lwz"](5, off + 12, 1),
                        GEN["li"](3, off + 16), GEN["stvx"](vd, 1, 3)]
            program += [GEN["lwz"](6 + lane, off + 16 + 4 * lane, 1) for lane in range(4)]
            native = run(program, site, opcode, forced=False)
            forced = run(program, site, opcode, forced=True)
            want = ((nj << 16) | 1, *expected)
            if native != forced or native != want:
                raise SystemExit(f"{name} NJ={nj} vD={vd}: native={native} forced={forced} want={want}")

print("vnmsubfp: 24 native/forced pairs passed with fused-code and executed-bridge witnesses")
