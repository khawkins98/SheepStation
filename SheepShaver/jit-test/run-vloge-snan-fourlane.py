#!/usr/bin/env python3
"""Literal unary vector-FP NaN matrix, including vlogefp SNaN quieting.

ALTIVECPEM Rev. 3 §3.2.5 requires a source NaN to retain its sign and payload;
only an SNaN's fraction quiet bit is set.  Invalid finite controls instead
produce canonical +QNaN.  This is deliberately literal, not interpreter-led.
"""
import os
import re
import runpy
import subprocess
import sys
from pathlib import Path

ROOT = Path(os.environ.get("NS_VLOGE_SNAN_TEST_ROOT", Path(__file__).resolve().parents[2])).resolve()
os.chdir(ROOT)
GENERATOR = ROOT / "SheepShaver/jit-test/gen-altivec-vectors.py"
BIN = ROOT / "SheepShaver/src/Unix/SheepShaver"
if not GENERATOR.is_file() or not BIN.is_file():
    raise SystemExit("VLOGE-SNAN ROOT INVALID: generator or binary missing at %s" % ROOT)
m = runpy.run_path(str(GENERATOR))

def bytes_of(values):
    return sum(([v >> 24 & 255, v >> 16 & 255, v >> 8 & 255, v & 255]
                for v in values), [])

# The first two lanes are positive and negative SNaNs.  The third is a
# noncanonical negative QNaN control; the final lane is a finite/special
# operation control.  Each expected word is an architecture literal.
CASES = (
    ("vrefp", 266, [0x7f801234, 0xff805678, 0xffc0abcd, 0x00000000],
     (0x7fc01234, 0xffc05678, 0xffc0abcd, 0x7f800000)),
    ("vrsqrtefp", 330, [0x7f801234, 0xff805678, 0xffc0abcd, 0xbf800000],
     (0x7fc01234, 0xffc05678, 0xffc0abcd, 0x7fc00000)),
    ("vexptefp", 394, [0x7f801234, 0xff805678, 0xffc0abcd, 0x3f800000],
     (0x7fc01234, 0xffc05678, 0xffc0abcd, 0x40000000)),
    ("vlogefp", 458, [0x7f801234, 0xff805678, 0xffc0abcd, 0xbf800000],
     (0x7fc01234, 0xffc05678, 0xffc0abcd, 0x7fc00000)),
)

failures = 0
runs = 0
for opname, xo, source, want_words in CASES:
    want = tuple("%08x" % word for word in want_words)
    for vd, alias in ((2, "distinct"), (1, "vd_eq_vb")):
        program = (m["nj_jit_entry"](0) + m["load_bytes"](1, bytes_of(source)) +
                   [m["vx"](vd, 0, 1, xo)] +
                   [m["li"](3, m["OFF"] + 0x30), m["stvx"](vd, 1, 3),
                    m["lwz"](5, m["OFF"] + 0x30, 1),
                    m["lwz"](6, m["OFF"] + 0x34, 1),
                    m["lwz"](7, m["OFF"] + 0x38, 1),
                    m["lwz"](8, m["OFF"] + 0x3c, 1)])
        hex_program = " ".join(m["H"](word) for word in program)
        for use_jit in (0, 1):
            for test_jit in (0, 1):
                runs += 1
                env = os.environ.copy()
                env.update(NS_USE_JIT=str(use_jit), NS_TEST_JIT=str(test_jit),
                           NS_TEST_DUMP="1", NS_TEST_HEX=hex_program)
                result = subprocess.run([str(BIN), "--config", "/dev/null"], env=env,
                                        text=True, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, timeout=60)
                print("=== CASE op=%s xo=%d destination=%s NS_USE_JIT=%d NS_TEST_JIT=%d ===" %
                      (opname, xo, alias, use_jit, test_jit))
                print("ARGV %s --config /dev/null" % BIN)
                print("ENV NS_USE_JIT=%d NS_TEST_JIT=%d NS_TEST_DUMP=1 NS_TEST_HEX=%s" %
                      (use_jit, test_jit, hex_program))
                print("EXIT %d" % result.returncode)
                print(result.stdout, end="" if result.stdout.endswith("\n") else "\n")
                line = next((line for line in result.stdout.splitlines()
                             if line.startswith("REGDUMP:")), "")
                got = dict(re.findall(r"(GPR[5-8])=([0-9A-Fa-f]+)", line))
                actual = tuple(got.get("GPR%d" % reg, "").lower() for reg in range(5, 9))
                native = "native blocks executed=" in result.stdout and "reached_sentinel=1" in result.stdout
                ok = result.returncode == 0 and actual == want and (native if test_jit else not native)
                print("VLOGE-SNAN op=%s destination=%s use_jit=%d test_jit=%d %s expected=%s got=%s" %
                      (opname, alias, use_jit, test_jit, "PASS" if ok else "FAIL",
                       "/".join(want), "/".join(actual)))
                failures += not ok
print("VLOGE-SNAN summary runs=%d failures=%d" % (runs, failures))
sys.exit(bool(failures))
