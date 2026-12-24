#!/usr/bin/env python3
"""Mutation check for test_ns_nk_memretry_q7.cpp (#1621 Q7, #1970).

WHY: the census's buckets are the part that can read a structural zero (a table edge
one entry short, an alias never folded, a verdict that ignores its leaf witness).  Each
mutation below plants one such defect in a temporary copy of ns_nk_memretry_q7.h; the
offline test must fail on every one and pass on the unmutated control.

Run from SheepShaver/src/machine: `python3 test_ns_nk_memretry_q7_mutations.py`.
Exit 0 only if the control passes and every mutation is killed.
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HEADER = os.path.join(HERE, "..", "..", "include", "ns_nk_memretry_q7.h")
TEST = os.path.join(HERE, "test_ns_nk_memretry_q7.cpp")

MUTATIONS = {
    "vec-end-short": ("NS_Q7_VEC_LEAF_END = 0x00f18620u", "NS_Q7_VEC_LEAF_END = 0x00f18618u"),
    "vec-lo-late": ("NS_Q7_VEC_LEAF_LO = 0x00f17e20u", "NS_Q7_VEC_LEAF_LO = 0x00f17e28u"),
    "no-alias-fold": ("if (pc >= 0x50300000u && pc < 0x50400000u)", "if (false)"),
    "scalar-hi-exclusive": ("return p >= NS_Q7_SCALAR_LEAF_LO && p <= NS_Q7_SCALAR_LEAF_HI;",
                            "return p >= NS_Q7_SCALAR_LEAF_LO && p < NS_Q7_SCALAR_LEAF_HI;"),
    "first-level-one-site": ("if (fault_pc == 0x500f50f4u || fault_pc == 0x500f5108u)",
                             "if (fault_pc == 0x500f50f4u)"),
    "leaf-range-before-exact": ("\tswitch (p) {",
                                "\tif (ns_q7_is_scalar_leaf(p)) return NS_Q7_LM_SCALAR_LEAF;\n\tswitch (p) {"),
    "bin-256-edge": ("if (n < 256u) return 3;", "if (n <= 256u) return 3;"),
    "verdict-ignores-leaf-witness": ("if (first_level_vec == 0 || vec_leaf_exec == 0)",
                                     "if (first_level_vec == 0)"),
    "nested-reads-zero": ("return nested_vec_leaf ? NS_Q7_NESTED_NONZERO : NS_Q7_NESTED_ZERO;",
                          "return NS_Q7_NESTED_ZERO;"),
}


def build_and_run(header_text, tmp):
    inc = os.path.join(tmp, "include")
    os.makedirs(inc, exist_ok=True)
    with open(os.path.join(inc, "ns_nk_memretry_q7.h"), "w") as f:
        f.write(header_text)
    exe = os.path.join(tmp, "t")
    c = subprocess.run(["clang++", "-std=c++11", "-I" + inc, "-include", "cstdint",
                        "-o", exe, TEST], capture_output=True, text=True, timeout=120)
    if c.returncode:
        return "COMPILE-FAIL"
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    return "PASS" if r.returncode == 0 else "FAIL"


def main():
    src = open(HEADER).read()
    ok = True
    with tempfile.TemporaryDirectory() as tmp:
        control = build_and_run(src, tmp)
        print(f"control-no-mutation: {control}")
        ok = control == "PASS"
        for name, (a, b) in MUTATIONS.items():
            if src.count(a) != 1:
                print(f"{name}: ANCHOR-MISSING (mutation not applied; NOT MEASURED)")
                ok = False
                continue
            res = build_and_run(src.replace(a, b), tmp)
            killed = res == "FAIL"
            print(f"{name}: {'KILLED' if killed else 'SURVIVED'} ({res})")
            ok = ok and killed
    print(f"test_ns_nk_memretry_q7 mutations: {'ALL KILLED' if ok else 'NOT ALL KILLED'} "
          f"({len(MUTATIONS)} cases)")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
