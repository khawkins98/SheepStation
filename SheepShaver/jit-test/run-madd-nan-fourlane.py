#!/usr/bin/env python3
"""Focused literal selected-NaN matrix for vmaddfp and vnmsubfp.

The VSCR path deliberately reuses the generator's established NJ entry and
four-word readback helpers.  The former evidence-only JS builder encoded its
own sequence and reported a false zero VSCR; keep this runner coupled to the
committed fixture implementation instead.
"""
import os
import re
import runpy
import sys
import tempfile
from pathlib import Path

# This runner is a standalone test-jit prerequisite, and must work from a
# foreign cwd.  Do not infer the checkout from run.sh: the harness-env test
# deliberately copies that file into a temporary tree.
ROOT = Path(os.environ.get("NS_MADD_NAN_TEST_ROOT", Path(__file__).resolve().parents[2])).resolve()
os.chdir(ROOT)
GENERATOR = ROOT / "SheepShaver/jit-test/gen-altivec-vectors.py"
if not GENERATOR.is_file():
    raise SystemExit("MADD-NAN ROOT INVALID: generator missing at %s" % GENERATOR)
JIT_TEST_DIR = str(Path(__file__).resolve().parent)
if JIT_TEST_DIR not in sys.path:
    sys.path.insert(0, JIT_TEST_DIR)
import conformance_pool
m = runpy.run_path(str(GENERATOR))

def words(values):
    return sum(([v >> 24 & 255, v >> 16 & 255, v >> 8 & 255, v & 255]
                for v in values), [])

# A(SNaN), B(SNaN), C(SNaN) and QNaN controls prove A/B/C priority and that
# vnmsubfp does not apply its arithmetic negate to a selected NaN.
A = [0x7f80a111, 0xffc0a222, 0x3f800000, 0xbf800000]
B = [0x7fc0b111, 0xff80b222, 0x7f80b333, 0xffc0b444]
C = [0x7fc0c111, 0x7fc0c222, 0xffc0c333, 0xff80c444]
WANT = ("7fc0a111", "ffc0a222", "7fc0b333", "ffc0b444")

# Every presence combination has four different sign/payload lanes.  These are
# literal architecture expectations, not interpreter-derived values.
N_A = [0x7f80a111, 0xff80a222, 0x7fc0a333, 0xffc0a444]
N_B = [0x7f80b111, 0xff80b222, 0x7fc0b333, 0xffc0b444]
N_C = [0x7f80c111, 0xff80c222, 0x7fc0c333, 0xffc0c444]
F_A = [0x40000000, 0xc0000000, 0x3f800000, 0xbf800000]
F_B = [0x40400000, 0xc0400000, 0x3f000000, 0xbf000000]
F_C = [0x40800000, 0xc0800000, 0x3f800000, 0xbf800000]
quiet = lambda v: tuple("%08x" % (x | 0x00400000) for x in v)
CASES = (("mixed", A, B, C, WANT),
         ("a-only", N_A, F_B, F_C, quiet(N_A)),
         ("b-only", F_A, N_B, F_C, quiet(N_B)),
         ("c-only", F_A, F_B, N_C, quiet(N_C)),
         ("a-b", N_A, N_B, F_C, quiet(N_A)),
         ("a-c", N_A, F_B, N_C, quiet(N_A)),
         ("b-c", F_A, N_B, N_C, quiet(N_B)),
         ("a-b-c", N_A, N_B, N_C, quiet(N_A)),
         # Non-NaN controls deliberately use exact arithmetic results.  They
         # cover ordinary finite lanes, signed-zero propagation, and +/-Inf.
         ("finite", F_A, F_B, F_C,
          {"vmaddfp": ("41300000", "40a00000", "3fc00000", "3f000000"),
           "vnmsubfp": ("c0a00000", "c1300000", "bf000000", "bfc00000")}),
         ("infinity", [0x7f800000,0xff800000,0x00000000,0x80000000],
          [0x3f800000,0xbf800000,0x00000000,0x80000000],
          [0x40000000,0x40000000,0x3f800000,0x3f800000],
          {"vmaddfp": ("7f800000", "ff800000", "00000000", "80000000"),
           # Rev. 3 p. 6-109 negates after rounding. Each zero lane
           # subtracts like-signed zeros, giving +0 before that negate.
           "vnmsubfp": ("ff800000", "7f800000", "80000000", "80000000")}))

items = []
for case_name, case_a, case_b, case_c, case_want in CASES:
    for opname, xo in (("vmaddfp", 46), ("vnmsubfp", 47)):
        for nj in (0, 0x00010000):
            for vd in (2, 1, 3, 4):
                # VA form is A, B(addend), C(multiplier).  Preserve the branch
                # boundary used by every committed NJ vector before the FP opcode.
                program = (m["nj_jit_entry"](nj | 1) +
                           m["load_bytes"](1, words(case_a)) +
                           m["load_bytes"](3, words(case_b)) +
                           m["load_bytes"](4, words(case_c)) +
                           [m["va"](vd, 1, 3, 4, xo)] +
                           [m["mfvscr"](5), m["li"](3, m["OFF"] + 0x20),
                            m["stvx"](5, 1, 3), m["lwz"](5, m["OFF"] + 0x2c, 1),
                            m["li"](3, m["OFF"] + 0x30), m["stvx"](vd, 1, 3),
                            m["lwz"](6, m["OFF"] + 0x30, 1),
                            m["lwz"](7, m["OFF"] + 0x34, 1),
                            m["lwz"](8, m["OFF"] + 0x38, 1), m["lwz"](9, m["OFF"] + 0x3c, 1)])
                hex_program = " ".join(m["H"](x) for x in program)
                expected = case_want[opname] if isinstance(case_want, dict) else case_want
                want = (("00010001" if nj else "00000001"),) + tuple(expected)
                for use_jit in (0, 1):
                    for test_jit in (0, 1):
                        items.append((case_name, opname, nj, vd, use_jit, test_jit, hex_program, want))

BIN = "SheepShaver/src/Unix/SheepShaver"
PREFS = "/dev/null"


def prepare_item(item):
    _, _, _, _, use_jit, test_jit, hex_program, _ = item
    env = os.environ.copy()
    env.pop("NS_TEST_HEX_FILE", None)
    env.pop("HOME", None)
    env.update(NS_USE_JIT=str(use_jit), NS_TEST_JIT=str(test_jit),
               NS_TEST_DUMP="1", NS_TEST_HEX=hex_program)
    return [BIN, "--config", PREFS], env


def score_item(item, env, p, exc):
    case_name, opname, nj, vd, use_jit, test_jit, _, want = item
    if exc is not None:
        out = str(exc)
        rc = -1
    else:
        out = (p.stdout or "") + (p.stderr or "")
        rc = p.returncode
    lines = []
    lines.append("=== CASE %s nj=%d vd=%d NS_USE_JIT=%d NS_TEST_JIT=%d ===" %
                 (case_name + ":" + opname, bool(nj), vd, use_jit, test_jit))
    lines.append("ARGV %s --config %s" % (BIN, PREFS))
    lines.append("ENV NS_USE_JIT=%d NS_TEST_JIT=%d NS_TEST_DUMP=1 NS_TEST_HEX=%s" %
                 (use_jit, test_jit, env["NS_TEST_HEX"]))
    lines.append("EXIT %d" % rc)
    lines.append(out.rstrip("\n") if out else "")
    line = next((x for x in out.splitlines() if x.startswith("REGDUMP:")), "")
    got = dict(re.findall(r"(GPR[5-9])=([0-9A-Fa-f]+)", line))
    actual = tuple(got.get("GPR%d" % i, "").lower() for i in range(5, 10))
    native = "native blocks executed=" in out and "reached_sentinel=1" in out
    ok = rc == 0 and actual == want and (native if test_jit else not native)
    lines.append("MADD-NAN %s nj=%d vd=%d use_jit=%d test_jit=%d %s got=%s" %
                 (case_name + ":" + opname, bool(nj), vd, use_jit, test_jit,
                  "PASS" if ok else "FAIL", "/".join(actual)))
    return ok, "\n".join(lines) + "\n"


failures = 0
jobs = conformance_pool.resolve_jobs()
with tempfile.TemporaryDirectory(prefix="madd-nan-pool-") as tmp:
    home_pool = conformance_pool.WorkerHomePool(Path(tmp), jobs)
    for _, (ok, block) in conformance_pool.run_hex_batch(
        items, prepare_item, score_item,
        binary=BIN, prefs=PREFS, home_pool=home_pool, jobs=jobs, timeout=120,
    ):
        print(block, end="")
        failures += not ok
print("MADD-NAN summary runs=%d failures=%d" % (len(items), failures))
sys.exit(bool(failures))
