#!/usr/bin/env python3
"""Literal unary vector-FP NaN matrix, including vlogefp SNaN quieting.

ALTIVECPEM Rev. 3 §3.2.5 requires a source NaN to retain its sign and payload;
only an SNaN's fraction quiet bit is set.  Invalid finite controls instead
produce canonical +QNaN.  This is deliberately literal, not interpreter-led.
"""
import os
import re
import runpy
import sys
import tempfile
from pathlib import Path

ROOT = Path(os.environ.get("NS_VLOGE_SNAN_TEST_ROOT", Path(__file__).resolve().parents[2])).resolve()
os.chdir(ROOT)
GENERATOR = ROOT / "SheepShaver/jit-test/gen-altivec-vectors.py"
BIN = ROOT / "SheepShaver/src/Unix/SheepShaver"
if not GENERATOR.is_file() or not BIN.is_file():
    raise SystemExit("VLOGE-SNAN ROOT INVALID: generator or binary missing at %s" % ROOT)
JIT_TEST_DIR = str(Path(__file__).resolve().parent)
if JIT_TEST_DIR not in sys.path:
    sys.path.insert(0, JIT_TEST_DIR)
import conformance_pool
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

items = []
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
                items.append((opname, xo, alias, want, use_jit, test_jit, hex_program))

PREFS = "/dev/null"


def prepare_item(item):
    _, _, _, _, use_jit, test_jit, hex_program = item
    env = os.environ.copy()
    env.pop("NS_TEST_HEX_FILE", None)
    env.pop("HOME", None)
    env.update(NS_USE_JIT=str(use_jit), NS_TEST_JIT=str(test_jit),
               NS_TEST_DUMP="1", NS_TEST_HEX=hex_program)
    return [str(BIN), "--config", PREFS], env


def score_item(item, env, result, exc):
    opname, xo, alias, want, use_jit, test_jit, hex_program = item
    if exc is not None:
        out = str(exc)
        rc = -1
    else:
        out = (result.stdout or "") + (result.stderr or "")
        rc = result.returncode
    lines = []
    lines.append("=== CASE op=%s xo=%d destination=%s NS_USE_JIT=%d NS_TEST_JIT=%d ===" %
                 (opname, xo, alias, use_jit, test_jit))
    lines.append("ARGV %s --config %s" % (BIN, PREFS))
    lines.append("ENV NS_USE_JIT=%d NS_TEST_JIT=%d NS_TEST_DUMP=1 NS_TEST_HEX=%s" %
                 (use_jit, test_jit, hex_program))
    lines.append("EXIT %d" % rc)
    lines.append(out.rstrip("\n") if out else "")
    line = next((line for line in out.splitlines() if line.startswith("REGDUMP:")), "")
    got = dict(re.findall(r"(GPR[5-8])=([0-9A-Fa-f]+)", line))
    actual = tuple(got.get("GPR%d" % reg, "").lower() for reg in range(5, 9))
    native = "native blocks executed=" in out and "reached_sentinel=1" in out
    ok = rc == 0 and actual == want and (native if test_jit else not native)
    lines.append("VLOGE-SNAN op=%s destination=%s use_jit=%d test_jit=%d %s expected=%s got=%s" %
                 (opname, alias, use_jit, test_jit, "PASS" if ok else "FAIL",
                  "/".join(want), "/".join(actual)))
    return ok, "\n".join(lines) + "\n"


failures = 0
jobs = conformance_pool.resolve_jobs()
with tempfile.TemporaryDirectory(prefix="vloge-snan-pool-") as tmp:
    home_pool = conformance_pool.WorkerHomePool(Path(tmp), jobs)
    for _, (ok, block) in conformance_pool.run_hex_batch(
        items, prepare_item, score_item,
        binary=BIN, prefs=PREFS, home_pool=home_pool, jobs=jobs, timeout=60,
    ):
        print(block, end="")
        failures += not ok
print("VLOGE-SNAN summary runs=%d failures=%d" % (len(items), failures))
sys.exit(bool(failures))
