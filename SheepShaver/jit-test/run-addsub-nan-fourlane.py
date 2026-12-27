#!/usr/bin/env python3
"""Literal selected-NaN matrix for vaddfp and vsubfp.

The vector-FP architecture selects the first NaN source in vA, then vB, and
quiets a selected SNaN without changing its sign or remaining payload bits.
This runner deliberately scores raw guest words rather than taking either
emulator engine as its oracle.
"""
import os
import re
import runpy
import sys
import tempfile
from pathlib import Path

ROOT = Path(os.environ.get("NS_ADDSUB_NAN_TEST_ROOT", Path(__file__).resolve().parents[2])).resolve()
os.chdir(ROOT)
GENERATOR = ROOT / "SheepShaver/jit-test/gen-altivec-vectors.py"
if not GENERATOR.is_file():
    raise SystemExit("ADDSUB-NAN ROOT INVALID: generator missing at %s" % GENERATOR)
JIT_TEST_DIR = str(Path(__file__).resolve().parent)
if JIT_TEST_DIR not in sys.path:
    sys.path.insert(0, JIT_TEST_DIR)
import conformance_pool
m = runpy.run_path(str(GENERATOR))

def words(values):
    return sum(([v >> 24 & 255, v >> 16 & 255, v >> 8 & 255, v & 255]
                for v in values), [])

# Lanes: selected SNaN(A), selected QNaN(A) over SNaN(B), selected SNaN(B),
# and selected QNaN(B).  Every payload/sign is distinct, so source priority,
# quieting, and preservation cannot agree by accident.
A = [0x7f80a111, 0xffc0a222, 0x3f800000, 0xbf800000]
B = [0x7fc0b111, 0xff80b222, 0xff80b333, 0x7fc0b444]
WANT = ("7fc0a111", "ffc0a222", "ffc0b333", "7fc0b444")

items = []
for opname, xo in (("vaddfp", 10), ("vsubfp", 74)):
    for vd in (2, 1, 3, 4):
        program = (m["nj_jit_entry"](0) +
                   m["load_bytes"](1, words(A)) +
                   m["load_bytes"](3, words(B)) +
                   [m["vx"](vd, 1, 3, xo)] +
                   [m["li"](3, m["OFF"] + 0x30), m["stvx"](vd, 1, 3),
                    m["lwz"](5, m["OFF"] + 0x30, 1),
                    m["lwz"](6, m["OFF"] + 0x34, 1),
                    m["lwz"](7, m["OFF"] + 0x38, 1),
                    m["lwz"](8, m["OFF"] + 0x3c, 1)])
        hex_program = " ".join(m["H"](x) for x in program)
        for use_jit in (0, 1):
            for test_jit in (0, 1):
                items.append((opname, vd, use_jit, test_jit, hex_program))

BIN = "SheepShaver/src/Unix/SheepShaver"
PREFS = "/dev/null"


def prepare_item(item):
    _, _, use_jit, test_jit, hex_program = item
    env = os.environ.copy()
    env.pop("NS_TEST_HEX_FILE", None)
    env.pop("HOME", None)
    env.update(NS_USE_JIT=str(use_jit), NS_TEST_JIT=str(test_jit),
               NS_TEST_DUMP="1", NS_TEST_HEX=hex_program)
    return [BIN, "--config", PREFS], env


def score_item(item, env, p, exc):
    opname, vd, use_jit, test_jit, _ = item
    if exc is not None:
        out = str(exc)
        rc = -1
    else:
        out = (p.stdout or "") + (p.stderr or "")
        rc = p.returncode
    lines = []
    lines.append("=== CASE %s vd=%d NS_USE_JIT=%d NS_TEST_JIT=%d ===" %
                 (opname, vd, use_jit, test_jit))
    lines.append("ARGV %s --config %s" % (BIN, PREFS))
    lines.append("ENV NS_USE_JIT=%d NS_TEST_JIT=%d NS_TEST_DUMP=1 NS_TEST_HEX=%s" %
                 (use_jit, test_jit, env["NS_TEST_HEX"]))
    lines.append("EXIT %d" % rc)
    lines.append(out.rstrip("\n") if out else "")
    line = next((x for x in out.splitlines() if x.startswith("REGDUMP:")), "")
    got = dict(re.findall(r"(GPR[5-8])=([0-9A-Fa-f]+)", line))
    actual = tuple(got.get("GPR%d" % i, "").lower() for i in range(5, 9))
    ok = rc == 0 and actual == WANT
    lines.append("ADDSUB-NAN %s vd=%d use_jit=%d test_jit=%d %s got=%s" %
                 (opname, vd, use_jit, test_jit, "PASS" if ok else "FAIL", "/".join(actual)))
    return ok, "\n".join(lines) + "\n"


failures = 0
jobs = conformance_pool.resolve_jobs()
with tempfile.TemporaryDirectory(prefix="addsub-nan-pool-") as tmp:
    home_pool = conformance_pool.WorkerHomePool(Path(tmp), jobs)
    for _, (ok, block) in conformance_pool.run_hex_batch(
        items, prepare_item, score_item,
        binary=BIN, prefs=PREFS, home_pool=home_pool, jobs=jobs, timeout=120,
    ):
        print(block, end="")
        failures += not ok
print("ADDSUB-NAN summary runs=%d failures=%d" % (len(items), failures))
sys.exit(bool(failures))
