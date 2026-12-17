#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Provenance:
#   Upstream repository: ibraud/SheepRazor (GPL-2.0-or-later, author Isaac Braud)
#   Upstream commits / files:
#     - 310e219e91 ("AltiVec floating point: follow the AltiVec manual on every engine")
#       tests/isa/altivec_fp.py
#     - e0509299ed ("tests/isa: check fres and frsqrte against the 32-bit PowerPC manual")
#       tests/isa/fp_estimate.py
#   Local adaptation:
#     Live interpreter and AArch64 JIT verifier driving SheepShaver's batch
#     NS_TEST_HEX_FILE harness and scoring every output against the independent
#     pure-Fraction rules in SheepShaver/tools/isa_fp_oracle.py.

"""Run SheepShaver interpreter and AArch64 JIT against pure-Fraction FP ISA oracles."""

import argparse
from fractions import Fraction
import os
from pathlib import Path
import re
import runpy
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import isa_fp_oracle as oracle  # noqa: E402

BIN = ROOT / "src/Unix/SheepShaver"
GEN = runpy.run_path(str(HERE / "gen-altivec-vectors.py"))
GEN_FP = runpy.run_path(str(HERE / "gen-fp-vectors.py"))
MOVES = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
LOAD32 = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]

CR_SEED = 0xA5C39E51  # Nonzero CR6 (0x5) and CR1 (0x5) detect missing or clobbered updates.
FPSCR_MFFS_F31 = 0xFFE0048E

F32_ONE = 0x3F800000
F32_NEG_ONE = 0xBF800000
F32_ONE_P1 = 0x3F800001
F32_NEG_ONE_M1 = 0xBF800001
F32_HALF_ULP = 0x33800000
F32_NEG_HALF_ULP = 0xB3800000
F32_POS_DEN = 0x00000001
F32_NEG_DEN = 0x80000001
F32_FLT_MIN = 0x00800000
F32_NEG_FLT_MIN = 0x80800000
F32_POS_ZERO = 0x00000000
F32_NEG_ZERO = 0x80000000
F32_POS_INF = 0x7F800000
F32_NEG_INF = 0xFF800000
F32_SNAN_A = 0x7F801111
F32_SNAN_B = 0xFF802222
F32_QNAN_A = 0x7FC03333
F32_QNAN_B = 0xFFC04444
F32_SNAN_C = 0x7F805555

F64_SIGN = 1 << 63
F64_INF = 0x7FF0000000000000
F64_SNAN = 0x7FF02468A0000001
F64_QNAN = 0xFFF82468A0000001


def enc_vx(vd, va, vb, xo, rc=0):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (rc << 10) | xo


def enc_va(vd, va, vb, vc, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


def enc_mtcrf(crm, rs):
    return 0x7C000120 | (rs << 21) | (crm << 12)


def load_vr_words(reg, words):
    raw = list(bytes.fromhex("".join(f"{w:08x}" for w in words)))
    return GEN["load_bytes"](reg, raw)


def f64_bits(number):
    return int.from_bytes(struct.pack(">d", float(number)), "big")


def build_altivec_cases():
    """Build test cases covering all 18 AltiVec FP ops + vcfsx/vcfux."""
    cases = []

    def add_case(tag, op_name, op_word, va, vb, vc, vd=8, va_reg=1, vb_reg=2, vc_reg=3):
        for nj in (0, 1):
            vscr = (nj << 16) | 1
            for rn in range(4):
                prog = GEN["nj_jit_entry"](vscr) + [
                    *LOAD32(CR_SEED),
                    enc_mtcrf(0xFF, 3),
                    GEN_FP["mtfsfi"](7, rn),
                    *load_vr_words(va_reg, va),
                ]
                if vb_reg != va_reg:
                    prog.extend(load_vr_words(vb_reg, vb))
                if vc_reg not in (va_reg, vb_reg) and op_name in ("vmaddfp", "vnmsubfp"):
                    prog.extend(load_vr_words(vc_reg, vc))
                prog.extend([
                    GEN["branch_rel"](4),  # start tested op in fresh JIT block
                    op_word,
                    FPSCR_MFFS_F31,
                ])
                cases.append({
                    "kind": "altivec",
                    "name": f"av-{op_name}-{tag}-nj{nj}-rn{rn}",
                    "op_name": op_name,
                    "op_word": op_word,
                    "va": va,
                    "vb": vb,
                    "vc": vc,
                    "vd": vd,
                    "vscr_in": vscr,
                    "cr_in": CR_SEED,
                    "rn": rn,
                    "hex": " ".join(f"{w:08x}" for w in prog),
                })

    # Binary arithmetic: vaddfp, vsubfp
    add_case("rne", "vaddfp", enc_vx(8, 1, 2, 10),
             (F32_ONE, F32_ONE_P1, F32_NEG_ONE, F32_NEG_ONE_M1),
             (F32_HALF_ULP, F32_HALF_ULP, F32_NEG_HALF_ULP, F32_NEG_HALF_ULP),
             (0, 0, 0, 0))
    add_case("nan-nj", "vaddfp", enc_vx(8, 1, 2, 10),
             (F32_QNAN_A, F32_POS_DEN, F32_POS_INF, F32_POS_ZERO),
             (F32_SNAN_B, F32_NEG_DEN, F32_NEG_INF, F32_NEG_ZERO),
             (0, 0, 0, 0))
    add_case("alias", "vaddfp", enc_vx(1, 1, 2, 10),
             (F32_ONE, F32_NEG_DEN, F32_SNAN_A, 0x40000000),
             (F32_HALF_ULP, F32_NEG_DEN, F32_QNAN_B, 0x40400000),
             (0, 0, 0, 0), vd=1)

    add_case("rne", "vsubfp", enc_vx(8, 1, 2, 74),
             (F32_ONE, F32_ONE_P1, F32_NEG_ONE, F32_NEG_ONE_M1),
             (F32_NEG_HALF_ULP, F32_NEG_HALF_ULP, F32_HALF_ULP, F32_HALF_ULP),
             (0, 0, 0, 0))
    add_case("nan-nj", "vsubfp", enc_vx(8, 1, 2, 74),
             (F32_QNAN_A, F32_NEG_DEN, F32_POS_INF, F32_POS_ZERO),
             (F32_SNAN_B, F32_POS_DEN, F32_POS_INF, F32_POS_ZERO),
             (0, 0, 0, 0))

    # Fused multiply-add / negative-multiply-sub: vmaddfp, vnmsubfp
    # Includes tiny pre-vs-post rounding NJ case (0x3F7FFFFF * 2^-126 + -0.0).
    add_case("rne-nj-tiny", "vmaddfp", enc_va(8, 1, 2, 3, 46),
             (F32_ONE, F32_ONE_P1, 0x3F7FFFFF, F32_POS_DEN),
             (F32_ONE, F32_ONE, F32_NEG_ZERO, F32_NEG_ZERO),
             (F32_HALF_ULP, F32_HALF_ULP, F32_FLT_MIN, F32_ONE))
    add_case("nan-prec", "vmaddfp", enc_va(8, 1, 2, 3, 46),
             (F32_SNAN_A, F32_ONE, F32_ONE, F32_POS_ZERO),
             (F32_QNAN_B, F32_QNAN_B, F32_ONE, F32_ONE),
             (F32_SNAN_C, F32_SNAN_C, F32_SNAN_C, F32_POS_INF))

    add_case("rne-zero", "vnmsubfp", enc_va(8, 1, 2, 3, 47),
             (F32_ONE, F32_ONE, F32_ONE_P1, F32_NEG_ONE_M1),
             (F32_ONE, F32_HALF_ULP, F32_NEG_HALF_ULP, F32_HALF_ULP),
             (F32_ONE, F32_ONE, F32_ONE, F32_ONE))
    add_case("nan-unneg", "vnmsubfp", enc_va(8, 1, 2, 3, 47),
             (F32_QNAN_A, F32_ONE, F32_ONE, F32_POS_ZERO),
             (F32_ONE, F32_SNAN_B, F32_ONE, F32_ONE),
             (F32_SNAN_C, F32_QNAN_B, F32_SNAN_C, F32_NEG_INF))

    # Min / Max: vmaxfp, vminfp
    add_case("zero-nan-nj", "vmaxfp", enc_vx(8, 1, 2, 1034),
             (F32_POS_ZERO, F32_NEG_ZERO, F32_QNAN_A, F32_POS_DEN),
             (F32_NEG_ZERO, F32_POS_ZERO, F32_SNAN_B, F32_NEG_ZERO),
             (0, 0, 0, 0))
    add_case("zero-nan-nj", "vminfp", enc_vx(8, 1, 2, 1098),
             (F32_POS_ZERO, F32_NEG_ZERO, F32_ONE, F32_NEG_DEN),
             (F32_NEG_ZERO, F32_POS_ZERO, F32_SNAN_B, F32_POS_ZERO),
             (0, 0, 0, 0))

    # Unary round-to-integer: vrfin, vrfiz, vrfip, vrfim
    rnd_inputs = (0x40200000, 0xC0200000, 0x40600000, 0xC0600000)  # 2.5, -2.5, 3.5, -3.5
    rnd_special = (F32_POS_DEN, F32_NEG_DEN, F32_SNAN_A, 0xBF000000)  # +den, -den, SNaN, -0.5
    for name, xo in (("vrfin", 522), ("vrfiz", 586), ("vrfip", 650), ("vrfim", 714)):
        add_case("ties", name, enc_vx(8, 0, 2, xo), (0, 0, 0, 0), rnd_inputs, (0, 0, 0, 0))
        add_case("den-snan", name, enc_vx(8, 0, 2, xo), (0, 0, 0, 0), rnd_special, (0, 0, 0, 0))

    # Compares: vcmpeqfp[.], vcmpgefp[.], vcmpgtfp[.], vcmpbfp[.]
    cmp_a = (F32_POS_ZERO, F32_POS_DEN, 0x40400000, F32_SNAN_A)
    cmp_b = (F32_NEG_ZERO, F32_POS_ZERO, 0x40000000, 0x40000000)
    cmp_all_eq = (F32_POS_ZERO, F32_POS_DEN, 0x3F800000, F32_NEG_DEN)
    cmp_all_eq_b = (F32_NEG_ZERO, F32_NEG_DEN, 0x3F800000, F32_POS_ZERO)
    for name, xo in (("vcmpeqfp", 198), ("vcmpgefp", 454), ("vcmpgtfp", 710), ("vcmpbfp", 966)):
        for rc in (0, 1):
            add_case(f"mixed-rc{rc}", name, enc_vx(8, 1, 2, xo, rc=rc), cmp_a, cmp_b, (0, 0, 0, 0))
            add_case(f"eq-rc{rc}", name, enc_vx(8, 1, 2, xo, rc=rc), cmp_all_eq, cmp_all_eq_b, (0, 0, 0, 0))

    # Estimates: vrefp, vrsqrtefp, vexptefp, vlogefp
    add_case("norm-spec", "vrefp", enc_vx(8, 0, 2, 266),
             (0, 0, 0, 0), (0x40400000, 0xC0400000, F32_POS_ZERO, F32_NEG_INF), (0, 0, 0, 0))
    add_case("den-nan", "vrefp", enc_vx(8, 0, 2, 266),
             (0, 0, 0, 0), (F32_POS_DEN, F32_NEG_DEN, F32_SNAN_A, F32_QNAN_B), (0, 0, 0, 0))

    add_case("norm-spec", "vrsqrtefp", enc_vx(8, 0, 2, 330),
             (0, 0, 0, 0), (0x3F803100, 0x40000000, F32_POS_ZERO, F32_NEG_ONE), (0, 0, 0, 0))
    add_case("den-nan", "vrsqrtefp", enc_vx(8, 0, 2, 330),
             (0, 0, 0, 0), (F32_POS_DEN, F32_FLT_MIN, F32_SNAN_A, F32_NEG_INF), (0, 0, 0, 0))

    add_case("norm-spec", "vexptefp", enc_vx(8, 0, 2, 394),
             (0, 0, 0, 0), (0x3F000000, 0xBF000000, 0x3FA66666, F32_NEG_INF), (0, 0, 0, 0))
    add_case("den-nan", "vexptefp", enc_vx(8, 0, 2, 394),
             (0, 0, 0, 0), (0xC3020000, F32_POS_DEN, F32_SNAN_A, F32_POS_INF), (0, 0, 0, 0))

    add_case("norm-spec", "vlogefp", enc_vx(8, 0, 2, 458),
             (0, 0, 0, 0), (0x40200000, 0x3E99999A, F32_POS_ZERO, F32_NEG_ONE), (0, 0, 0, 0))
    add_case("den-nan", "vlogefp", enc_vx(8, 0, 2, 458),
             (0, 0, 0, 0), (F32_POS_DEN, F32_FLT_MIN, F32_SNAN_A, F32_QNAN_B), (0, 0, 0, 0))

    # Fixed-to-float RNE: vcfsx, vcfux
    add_case("uimm0", "vcfsx", enc_vx(8, 0, 2, 842),
             (0, 0, 0, 0), (0x01000001, 0x01000003, 0xFEFFFFFF, 0xFEFFFFFD), (0, 0, 0, 0))
    add_case("uimm5", "vcfsx", enc_vx(8, 5, 2, 842),
             (0, 0, 0, 0), (0x00000020, 0xFFFFFFE0, 0x80000000, 0x7FFFFFFF), (0, 0, 0, 0))
    add_case("uimm0", "vcfux", enc_vx(8, 0, 2, 778),
             (0, 0, 0, 0), (0x01000001, 0x01000003, 0x80000001, 0xFFFFFFFF), (0, 0, 0, 0))
    add_case("uimm4", "vcfux", enc_vx(8, 4, 2, 778),
             (0, 0, 0, 0), (0x00000010, 0x00000020, 0x80000000, 0xFFFFFFFF), (0, 0, 0, 0))

    return cases


def build_scalar_estimate_cases():
    """Build scalar fres and frsqrte test cases across RN=0..3 and Rc=0..1."""
    cases = []
    specials_common = [
        ("pos-zero", 0),
        ("neg-zero", F64_SIGN),
        ("pos-inf", F64_INF),
        ("neg-inf", F64_SIGN | F64_INF),
        ("snan", F64_SNAN),
        ("qnan", F64_QNAN),
    ]
    fres_values = [
        ("norm-3", Fraction(3)),
        ("norm-5_4", Fraction(5, 4)),
        ("norm-7_2", Fraction(7, 2)),
        ("neg-3", -Fraction(3)),
        ("exp-m120", Fraction(2) ** -120),
        ("exp-120", Fraction(2) ** 120),
        ("exp-127", Fraction(2) ** 127),
        ("exp-128", Fraction(2) ** 128),
        ("exp-140", Fraction(2) ** 140),
        ("ovf-m140", Fraction(2) ** -140),
        ("ovf-neg-m200", -(Fraction(2) ** -200)),
        ("unf-200", Fraction(2) ** 200),
        ("sub-m1050", Fraction(2) ** -1050),
    ]
    frsqrte_values = [
        ("norm-3", Fraction(3)),
        ("norm-5_4", Fraction(5, 4)),
        ("norm-7_2", Fraction(7, 2)),
        ("exp-m120", Fraction(2) ** -120),
        ("exp-120", Fraction(2) ** 120),
        ("exp-m200", Fraction(2) ** -200),
        ("exp-200", Fraction(2) ** 200),
        ("exp-m1000", Fraction(2) ** -1000),
        ("exp-1000", Fraction(2) ** 1000),
        ("sub-m1050", Fraction(2) ** -1050),
        ("neg-norm", -Fraction(1)),
    ]

    for op_name in ("fres", "frsqrte"):
        inputs = specials_common + [
            (lbl, f64_bits(val)) for lbl, val in (fres_values if op_name == "fres" else frsqrte_values)
        ]
        for lbl, frb_bits in inputs:
            for rn in range(4):
                for rc in (0, 1):
                    for alias in (False, True):
                        dest = 2 if alias else 1
                        op_word = ((59 << 26 | 24 << 1) if op_name == "fres" else (63 << 26 | 26 << 1))
                        op_word |= (dest << 21) | (2 << 11) | rc
                        prog = [
                            *LOAD32(CR_SEED),
                            enc_mtcrf(0xFF, 3),
                            GEN_FP["mtfsfi"](0, 0),
                            GEN_FP["mtfsfi"](7, rn),
                            *MOVES["load_fpr"](2, frb_bits, LOAD32),
                            *MOVES["load_fpr"](1, 0x4000000000000000, LOAD32),
                            GEN["branch_rel"](4),  # start target op in fresh block
                            op_word,
                            FPSCR_MFFS_F31,
                        ]
                        cases.append({
                            "kind": "scalar",
                            "name": f"sc-{op_name}-{lbl}-rn{rn}-rc{rc}-a{int(alias)}",
                            "op_name": op_name,
                            "op_word": op_word,
                            "frb_in": frb_bits,
                            "fpscr_in": rn,
                            "cr_in": CR_SEED,
                            "dest": dest,
                            "hex": " ".join(f"{w:08x}" for w in prog),
                        })
    return cases


def parse_batch_regdumps(stderr_text):
    """Parse === VECTOR name === blocks and REGDUMP lines from batch stderr."""
    results = {}
    current_name = None
    current_lines = []
    for line in stderr_text.splitlines():
        m = re.match(r"^=== VECTOR (\S+) ===$", line)
        if m:
            if current_name is not None:
                results[current_name] = "\n".join(current_lines)
            current_name = m.group(1)
            current_lines = []
        elif current_name is not None:
            current_lines.append(line)
    if current_name is not None:
        results[current_name] = "\n".join(current_lines)

    parsed = {}
    for name, block in results.items():
        m = re.search(r"REGDUMP: (.*)", block)
        if not m:
            raise RuntimeError(f"missing REGDUMP for vector {name}:\n{block}")
        fields = dict(tok.split("=", 1) for tok in m.group(1).split())
        parsed[name] = (fields, block)
    return parsed


def vr_lanes(fields, vr):
    s = fields[f"VR{vr}"]
    return tuple(int(s[i * 8:(i + 1) * 8], 16) for i in range(4))


def run_batch(binary, prefs, home, hex_file, route, extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX_FILE=str(hex_file),
        NS_TEST_DUMP="1",
    )
    if route != "interp":
        env["NS_TEST_JIT"] = "1"
    if extra_env:
        env.update(extra_env)
    proc = subprocess.run(
        [str(binary), "--config", str(prefs)],
        env=env,
        capture_output=True,
        text=True,
        timeout=120,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"batch run failed route={route} rc={proc.returncode}\n{proc.stdout}\n{proc.stderr}")
    return parse_batch_regdumps(proc.stderr)


def score_results(cases, parsed_by_name, route, *, corrupt_oracle=False):
    failures = []
    ambiguous_count = 0
    for idx, case in enumerate(cases):
        if case["name"] not in parsed_by_name:
            failures.append(f"{case['name']} ({route}): missing from batch REGDUMP")
            continue
        fields, block = parsed_by_name[case["name"]]
        if route != "interp":
            if "native blocks executed=" not in block or "reached_sentinel=1" not in block:
                failures.append(f"{case['name']} ({route}): did not reach native JIT sentinel")
                continue
        if case["kind"] == "altivec":
            vd_out = vr_lanes(fields, case["vd"])
            if corrupt_oracle and idx == 0:
                vd_out = (vd_out[0] ^ 1, vd_out[1], vd_out[2], vd_out[3])
            cr_out = int(fields["CR"], 16)
            fpscr_out = int(fields["FPR31"], 16) & 0xFFFFFFFF
            bad, amb = oracle.check_altivec_fp_case(
                case["op_name"], case["op_word"],
                case["va"], case["vb"], case["vc"],
                case["vscr_in"], case["cr_in"], vd_out, cr_out,
            )
            if (fpscr_out & 3) != case["rn"]:
                bad.append(f"FPSCR[RN]={fpscr_out & 3}, want {case['rn']}")
            if amb:
                ambiguous_count += 1
            for msg in bad:
                failures.append(f"{case['name']} ({route}): {msg}")
        else:
            frd_out = int(fields[f"FPR{case['dest']}"], 16)
            if corrupt_oracle and idx == 0:
                frd_out ^= 1 << 63
            fpscr_out = int(fields["FPR31"], 16) & 0xFFFFFFFF
            cr_out = int(fields["CR"], 16)
            bad = oracle.check_scalar_estimate_case(
                case["op_name"], case["op_word"],
                case["frb_in"], case["fpscr_in"], case["cr_in"],
                frd_out, fpscr_out, cr_out, check_exceptions=False,
            )
            for msg in bad:
                failures.append(f"{case['name']} ({route}): {msg}")
    return failures, ambiguous_count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=BIN)
    parser.add_argument("--routes", nargs="+", default=["interp", "jit"],
                        choices=["interp", "jit", "jit-spec0"])
    parser.add_argument("--corrupt-oracle", action="store_true",
                        help="negative control: flip one result bit and require non-zero failure")
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)

    av_cases = build_altivec_cases()
    sc_cases = build_scalar_estimate_cases()
    all_cases = av_cases + sc_cases

    total_failures = 0
    with tempfile.TemporaryDirectory(prefix="ss-isa-fp-oracles-") as d:
        tmp = Path(d)
        prefs = tmp / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        hex_file = tmp / "vectors.hex"
        hex_file.write_text("".join(f"{c['name']}\t{c['hex']}\n" for c in all_cases))

        for route in args.routes:
            home = tmp / f"home-{route}"
            home.mkdir()
            extra = {"NS_JIT_ALTIVEC_FP_SPEC": "0"} if route == "jit-spec0" else None
            parsed = run_batch(binary, prefs, home, hex_file, route, extra_env=extra)
            failures, amb = score_results(all_cases, parsed, route, corrupt_oracle=args.corrupt_oracle)
            for msg in failures[:40]:
                print(f"FAIL: {msg}")
            print(
                f"ISA-FP-ORACLE route={route} altivec={len(av_cases)} "
                f"scalar={len(sc_cases)} ambiguous_nj={amb} failures={len(failures)}"
            )
            total_failures += len(failures)

    return 1 if total_failures else 0


if __name__ == "__main__":
    sys.exit(main())
