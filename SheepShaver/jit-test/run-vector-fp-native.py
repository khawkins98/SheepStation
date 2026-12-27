#!/usr/bin/env python3
"""Check exact vector FP results and the executed native and bridge routes."""

import argparse
import os
from pathlib import Path
import re
import runpy
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool
GEN = runpy.run_path(str(ROOT / "jit-test/gen-altivec-vectors.py"))
GEN_FP = runpy.run_path(str(ROOT / "jit-test/gen-fp-vectors.py"))
BIN = ROOT / "src/Unix/SheepShaver"
PREFS = ROOT / "e2e/config/test.prefs.template"
ONE = 0x3f800000
NEGZERO = 0x80000000
INF = 0x7f800000
QNAN = 0x7fc00000
def match_native_route(form, words):
    if form == "vnmsubfp":
        # Either fast path (FNEG + FMLA + FCMEQ/UMINV/FMOV/CBZ + FNEG on V16..V31)
        # or legacy inline rollback (FNEG v3,v1; FMLA v3,v0,v2; FNEG v3,v3).
        has_fneg = any((w & 0xFFFFFC00) == 0x6EA0F800 for w in words)
        has_fmla = any((w & 0xFFE0FC00) == 0x4E20CC00 for w in words)
        return has_fneg and has_fmla
    if form == "vcmpgtfp":
        return any((w & 0xFFE0FC00) == 0x6EA0E400 for w in words)
    if form == "vrsqrtefp":
        has_fsqrt = any((w & 0xFFFFFC00) == 0x6EA1F800 for w in words)
        has_fmov1 = 0x4F03F602 in words
        has_fdiv = any((w & 0xFFE0FC00) == 0x6E20FC00 for w in words)
        return has_fsqrt and has_fmov1 and has_fdiv
    return False


ROUTES = {
    "vnmsubfp": ("NS_JIT_SKIP_VAO", "47"),
    "vcmpgtfp": ("NS_JIT_SKIP_VXO", "710"),
    "vrsqrtefp": ("NS_JIT_SKIP_VXO", "330"),
}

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


def prepare_run(req):
    form, program, site, _opcode, forced, _visits, _check_fpscr = req
    env = {key: value for key, value in os.environ.items() if not key.startswith("NS_")}
    env.update(NS_TEST_JIT="1", NS_TEST_DUMP="1", NS_TEST_HEX=" ".join(map(GEN["H"], program)),
               NS_JIT_DEBUG_PC=f"{site:x}", NS_JIT_DUMP_ARM64=f"{site:x}",
               NS_WP3_BRIDGE_COUNTS="1")
    skip_env, xo = ROUTES[form]
    if forced:
        env[skip_env] = xo
    return [str(BIN), "--config", str(PREFS)], env


def score_run(req, _env, result, exc):
    form, _program, site, opcode, forced, visits, check_fpscr = req
    if exc is not None:
        raise SystemExit(f"{form} dispatch failed (forced={forced}): {exc}")
    log = (result.stdout or "") + (result.stderr or "")
    expected_source = f"JIT-DBG {site:08x}: source +0 op={opcode:08x}"
    emitted = re.search(rf"\[JIT-DUMP-ARM64\] ppc={site:08x}\.\.[^\n]*\n"
                        r"((?:  \+[^\n]*\n)+)", log)
    words = [int(tok, 16) for tok in re.sub(r"\+[0-9a-f]+:", "", emitted[1]).split()] if emitted else []
    native = match_native_route(form, words)
    bridge = re.search(r"^\[WP3-BRIDGE\].* phase=opcode-test .* classes=(.*)$", log, re.M)
    hits = re.search(rf"(?:^|,){form}:(\d+)(?:,|$)", bridge[1]) if bridge else None
    fallback = f"FALLBACK->inline-interp at +0 op={opcode:08x}" in log
    dump = re.search(r"^REGDUMP:.*$", log, re.M)
    if (result.returncode or log.count(expected_source) != 1 or not emitted or not bridge or not dump
            or "reached_sentinel=1" not in log
            or native != (not forced) or fallback != forced
            or (int(hits[1]) if hits else 0) != (visits if forced else 0)):
        raise SystemExit(f"{form} dispatch failed (forced={forced})\n{log}")
    regs = dict(re.findall(r"GPR([5-9]|10|11)=([0-9a-fA-F]+)", dump[0]))
    if check_fpscr and regs["10"] != regs["11"]:
        raise SystemExit(f"{form} changed guest FPSCR (forced={forced})\n{dump[0]}")
    return tuple(int(regs[str(reg)], 16) for reg in range(5, 10))


def execute_runs(reqs):
    jobs = conformance_pool.resolve_jobs()
    with tempfile.TemporaryDirectory(prefix="vec-fp-native-pool-") as tmp:
        home_pool = conformance_pool.WorkerHomePool(Path(tmp), jobs)
        return [
            outcome
            for _, outcome in conformance_pool.run_hex_batch(
                reqs, prepare_run, score_run,
                binary=BIN, prefs=PREFS, home_pool=home_pool, jobs=jobs, timeout=30, cwd=ROOT,
            )
        ]


def build_check_reqs(form, name, nj, vd, operand_setup, opcode, expected=None, rn=0):
    vscr = (nj << 16) | 1
    off = GEN["OFF"] + 0x20
    program = [GEN_FP["mtfsfi"](7, rn)] + GEN["nj_jit_entry"](vscr) + operand_setup
    program += GEN_FP["grabfpscr"](10, off) + [GEN["branch_rel"](4)]
    site = 0x10004000 + 4 * len(program)
    program += [opcode, GEN["mfvscr"](5), GEN["li"](3, off),
                GEN["stvx"](5, 1, 3), GEN["lwz"](5, off + 12, 1),
                GEN["li"](3, off + 16), GEN["stvx"](vd, 1, 3)]
    program += [GEN["lwz"](6 + lane, off + 16 + 4 * lane, 1) for lane in range(4)]
    program += GEN_FP["grabfpscr"](11, off)
    meta = (form, name, nj, rn, vd, vscr, expected)
    reqs = [
        (form, program, site, opcode, False, 1, True),
        (form, program, site, opcode, True, 1, True),
    ]
    return reqs, meta


def verify_check_pair(meta, native, forced):
    form, name, nj, rn, vd, vscr, expected = meta
    if native != forced or native[0] != vscr or (expected is not None and native[1:] != expected):
        raise SystemExit(f"{form} {name} NJ={nj} RN={rn} vD={vd}: "
                         f"native={native} forced={forced} expected={expected}")
    return native[1:]


def check_vnmsubfp():
    reqs = []
    metas = []
    for name, a, b, c, java, nonjava in CASES:
        for nj, expected in enumerate((java, nonjava)):
            for vd in (1, 2, 3, 4):
                pair, meta = build_check_reqs("vnmsubfp", name, nj, vd,
                                              load(1, a) + load(3, b) + load(4, c),
                                              GEN["va"](vd, 1, 3, 4, 47), expected)
                reqs.extend(pair)
                metas.append(meta)
    a = (ONE, 0xbf800000, ONE, ONE)
    b = (0xb3800000, 0x33800000, ONE, 0x33800000)
    setup = load(1, a) + load(3, b) + load(4, (ONE,) * 4)
    extremes = (load(1, (0x7f7fffff, 0xff7fffff, 1, 0x80000001))
                + load(3, (0,) * 4) + load(4, (0x40000000, 0x40000000, 0x3e800000, 0x3e800000)))
    opcode = GEN["va"](2, 1, 3, 4, 47)
    for nj in (0, 1):
        # ALTIVECPEM Rev. 3 §3.2.3: AltiVec FP always uses round-to-nearest-even
        # regardless of FPSCR[RN].
        for rn in range(4):
            expected = (0xbf800000, ONE, NEGZERO, 0xbf7fffff)
            pair, meta = build_check_reqs("vnmsubfp", "directed half-ULP", nj, 2, setup, opcode, expected, rn)
            reqs.extend(pair)
            metas.append(meta)
            underflow = (NEGZERO, 0) if nj else (NEGZERO, 0)
            expected = (0xff800000, INF, *underflow)
            pair, meta = build_check_reqs("vnmsubfp", "directed range", nj, 2, extremes, opcode, expected, rn)
            reqs.extend(pair)
            metas.append(meta)
    results = execute_runs(reqs)
    for idx, meta in enumerate(metas):
        verify_check_pair(meta, results[2 * idx], results[2 * idx + 1])
    return 40


def check_vcmpgtfp():
    greater = 0xffffffff
    cases = (
        ((0x7f801234, ONE, NEGZERO, INF), (ONE, 0xffc05678, 0, ONE),
         (0, 0, 0, greater), (0, 0, 0, greater)),
        ((0xff801234, ONE, 0xffc05678, INF), (ONE, 0x7f805678, ONE, 0x7fc01234),
         (0, 0, 0, 0), (0, 0, 0, 0)),
        ((1, 0, 0x00800000, 0x80000001), (0, 0x80000001, 0x007fffff, 0),
         (greater, greater, greater, 0), (0, 0, greater, 0)),
    )
    reqs = []
    metas = []
    for a, b, java, nonjava in cases:
        for nj, expected in enumerate((java, nonjava)):
            for vd in (1, 2, 3):
                pair, meta = build_check_reqs("vcmpgtfp", "ordered", nj, vd,
                                              load(1, a) + load(3, b),
                                              GEN["vx"](vd, 1, 3, 710), expected)
                reqs.extend(pair)
                metas.append(meta)
    # Call one cached guest block across an mtvscr change. Both true lanes
    # become false when the two signed subnormal operands flush to zero.
    opcode = GEN["vx"](2, 1, 3, 710)
    site = 0x10004004
    # Preserve the harness return address while the two calls use LR.
    program = [GEN["branch_rel"](12), opcode, 0x4e800020, 0x7d4802a6]  # blr, mflr r10
    program += load(1, (1, 0, ONE, INF)) + load(3, (0, 0x80000001, 0, INF))
    off = GEN["OFF"] + 0x30
    for vscr, reg in ((1, 6), (0x10001, 8)):
        program += GEN["set_vscr"](vscr)
        program += [GEN["branch_rel"](4 * (1 - len(program))) | 1, GEN["li"](3, off),
                    GEN["stvx"](2, 1, 3), GEN["lwz"](reg, off, 1), GEN["lwz"](reg + 1, off + 4, 1)]
    program += [GEN["mfvscr"](5), GEN["li"](3, off), GEN["stvx"](5, 1, 3),
                GEN["lwz"](5, off + 12, 1), 0x7d4803a6]  # mtlr r10
    reused_idx = len(reqs)
    for forced in (False, True):
        reqs.append(("vcmpgtfp", program, site, opcode, forced, 2, False))
    results = execute_runs(reqs)
    for idx, meta in enumerate(metas):
        verify_check_pair(meta, results[2 * idx], results[2 * idx + 1])
    for offset, forced in enumerate((False, True)):
        result = results[reused_idx + offset]
        if result != (0x10001, greater, greater, 0, 0):
            raise SystemExit(f"vcmpgtfp NJ change at reused PC: forced={forced}, got={result}")
    return 6 * len(cases) + 1


def check_vrsqrtefp():
    cases = (
        ((0, NEGZERO, INF, 0xff800000), (INF, 0xff800000, 0, QNAN),
         (INF, 0xff800000, 0, QNAN)),
        ((0x7f801234, 0xff805678, 0xffc0abcd, 0xbf800000),
         (0x7fc01234, 0xffc05678, 0xffc0abcd, QNAN),
         (0x7fc01234, 0xffc05678, 0xffc0abcd, QNAN)),
        ((1, 0x80000001, 0x007fffff, 0x807fffff),
         (0x64b504f3, QNAN, 0x5f000001, QNAN), (INF, 0xff800000, INF, 0xff800000)),
        # 0x3f803100 distinguishes binary32 sqrt/divide from widened arithmetic.
        ((0x3f803100, 0x40000000, 0x40400000, 0x00800000),
         (0x3f7fcf0d, 0x3f3504f3, 0x3f13cd3a, 0x5f000000),
         (0x3f7fcf0d, 0x3f3504f3, 0x3f13cd3a, 0x5f000000)),
        ((0x00800001, 0x3f7fffff, 0x7f7fffff, 0x42960001), None, None),
    )
    reqs = []
    metas = []
    rn_groups = []
    for vb, vd in ((1, 1), (1, 2)):
        for nj in (0, 1):
            for words, java, nonjava in cases:
                group_indices = []
                for rn in range(4):
                    pair, meta = build_check_reqs("vrsqrtefp", "sqrt/divide", nj, vd, load(vb, words),
                                                  GEN["vx"](vd, 0, vb, 330),
                                                  (java, nonjava)[nj], rn)
                    group_indices.append(len(metas))
                    reqs.extend(pair)
                    metas.append(meta)
                if words[0] == 0x3f803100:
                    rn_groups.append(group_indices)
    exponents = (0, 1, 2, 31, 63, 64, 126, 127, 128, 129, 190, 253, 254)
    for exponent in exponents:
        words = tuple((exponent << 23) | fraction for fraction in (1, 0x13b515, 0x400000, 0x7ffffe))
        for nj in (0, 1):
            for rn in range(4):
                vd = 1 + (rn & 1)
                pair, meta = build_check_reqs("vrsqrtefp", f"biased exponent {exponent}", nj, vd, load(1, words),
                                              GEN["vx"](vd, 0, 1, 330), rn=rn)
                reqs.extend(pair)
                metas.append(meta)
    results = execute_runs(reqs)
    lanes = [verify_check_pair(meta, results[2 * idx], results[2 * idx + 1])
             for idx, meta in enumerate(metas)]
    for group in rn_groups:
        if len({lanes[idx] for idx in group}) != 1:
            raise SystemExit("vrsqrtefp rounding depended on FPSCR[RN]")
    return 80 + len(exponents) * 8


def main():
    checks = {"vnmsubfp": check_vnmsubfp, "vcmpgtfp": check_vcmpgtfp,
              "vrsqrtefp": check_vrsqrtefp}
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("form", choices=checks)
    form = parser.parse_args().form
    print(f"{form}: {checks[form]()} exact native/forced pairs passed with executed route witnesses")


if __name__ == "__main__":
    main()
