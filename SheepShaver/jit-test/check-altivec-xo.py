#!/usr/bin/env python3
# AltiVec dead-XO guard (issue #202).
#
# WHAT THIS GUARDS
# ----------------
# The AArch64 JIT's AltiVec dispatch (compile_one() in
# src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp) switches on the raw 11-bit XO
# (`vxo = op & 0x7FF`). Every `case N:` label in that switch is only reachable if
# some real primary-opcode-4 VX/VXR-form instruction actually decodes to raw XO
# N. VX rows contribute N; VXR rows contribute both N and N|0x400 because the
# record bit is bit 10 of the raw 11-bit dispatch value.
#
# A `case` at an XO with NO decode-table entry is DEAD: no real guest instruction
# can ever hit it. Historically several such cases were mislabeled with real op
# names (e.g. XO 354/418 labelled "vexptefp/vlogefp" whose REAL XOs are 394/458;
# XO 814/878/942/1006 labelled "vupk*" whose REAL XOs are 526/590/654/718). They
# were latent traps: a future contributor could "implement" one and silently break
# dispatch, or believe an op is native when it actually falls through to interp.
# PR audit (#202) removed the six known dead cases; this script fails the build if
# any AltiVec vxo case is (re-)introduced at a non-decodable XO.
#
# SELF-VALIDATION (so the guard can't silently rot into a no-op)
# --------------------------------------------------------------
# The script hard-errors (exit 2) rather than passing if it cannot do its job:
#   - either source file missing/unreadable,
#   - the `vxo = op & 0x7FF` switch marker or its terminating `switch (vao)` marker
#     not found (structure moved -> the case-extraction window is invalid),
#   - zero vxo cases parsed (parse clearly broke),
#   - zero VX/VXR decode XOs parsed (decode-table parse clearly broke).
# Only a clean parse of BOTH sides can yield a pass. A real dead case exits 1.
#
# Note: this checks only the 11-bit `switch (vxo)` block. The separate 6-bit
# `switch (vao)` (VA-form: vperm/vsel/vmadd* etc.) uses `op & 0x3F` and is not in
# scope here (its labels are dense and distinct).

import re
import sys
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))  # SheepShaver/
JIT = os.path.join(ROOT, "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-alu.cpp")
DEC = os.path.join(ROOT, "src/kpx_cpu/src/cpu/ppc/ppc-decode.cpp")


def die(msg):
    sys.stderr.write("ALTIVEC-XO-GUARD: SELF-CHECK FAILED: %s\n" % msg)
    sys.exit(2)


def read(path):
    try:
        with open(path) as f:
            return f.read()
    except OSError as e:
        die("cannot read %s (%s)" % (path, e))


def main():
    jit = read(JIT)
    dec = read(DEC)

    # 1. Isolate the `switch (vxo)` block: from the `vxo = op & 0x7FF` marker up to
    #    the `switch (vao)` marker that ends it. Both markers are load-bearing; if
    #    either moved we refuse to run (rather than scan the wrong window).
    m_start = re.search(r'vxo\s*=\s*op\s*&\s*0x7[fF][fF]', jit)
    if not m_start:
        die("could not find the `vxo = op & 0x7FF` switch marker in ppc-jit.cpp")
    m_end = re.search(r'switch\s*\(\s*vao\s*\)', jit[m_start.end():])
    if not m_end:
        die("could not find the terminating `switch (vao)` marker after the vxo switch")
    block = jit[m_start.end(): m_start.end() + m_end.start()]

    # `case <decimal>:` labels inside the vxo block. (AltiVec cases are all decimal.)
    vxo_cases = sorted(set(int(x) for x in re.findall(r'\bcase\s+(\d+)\s*:', block)))
    if not vxo_cases:
        die("parsed zero vxo case labels (case-extraction regex or window is wrong)")

    # 2. Raw VX/VXR dispatch values with primary opcode 4.  VXR's Rc bit is
    # outside the decode table's 10-bit XO field but inside `op & 0x7ff`.
    vx_xos = set()
    for form, xo in re.findall(r'\b(VX|VXR)_form,\s*4,\s*(\d+)\s*,', dec):
        value = int(xo)
        vx_xos.add(value)
        if form == "VXR":
            vx_xos.add(value | 0x400)
    if not vx_xos:
        die("parsed zero VX/VXR-form primary-4 XOs from ppc-decode.cpp")

    # 3. A vxo case with no decode-table entry is dead/mislabeled.
    dead = [c for c in vxo_cases if c not in vx_xos]

    if dead:
        sys.stderr.write(
            "ALTIVEC-XO-GUARD: FAIL -- %d AltiVec vxo case(s) at non-decodable XO(s): %s\n"
            % (len(dead), ", ".join(str(d) for d in dead))
        )
        sys.stderr.write(
            "  Each is unreachable by real guest code (no `..._form, 4, XO,` row in "
            "ppc-decode.cpp). Remove the case, or if it IS a real op, fix its XO to the "
            "value the decode table uses (real vexptefp=394/vlogefp=458, "
            "vupk{h,l}s{b,h}=526/590/654/718). See issue #202.\n"
        )
        sys.exit(1)

    # #1260 / #36: All 12 saturating add/sub forms and all 6 saturating pack
    # forms now lower natively via emit_vsat_addsub() and emit_vpk_*_sat() with
    # exact sticky VSCR[SAT] (hardware FPSR.QC + software rollback). Verify every
    # route explicitly so no one can restore a status-dropping NEON emitter.
    sat_native_routes = (
        (512,  r'\bcase\s+512\s*:\s*emit_vsat_addsub\s*\('),
        (576,  r'\bcase\s+576\s*:\s*emit_vsat_addsub\s*\('),
        (640,  r'\bcase\s+640\s*:\s*emit_vsat_addsub\s*\('),
        (768,  r'\bcase\s+768\s*:\s*emit_vsat_addsub\s*\('),
        (832,  r'\bcase\s+832\s*:\s*emit_vsat_addsub\s*\('),
        (896,  r'\bcase\s+896\s*:\s*emit_vsat_addsub\s*\('),
        (1536, r'\bcase\s+1536\s*:\s*emit_vsat_addsub\s*\('),
        (1600, r'\bcase\s+1600\s*:\s*emit_vsat_addsub\s*\('),
        (1664, r'\bcase\s+1664\s*:\s*emit_vsat_addsub\s*\('),
        (1792, r'\bcase\s+1792\s*:\s*emit_vsat_addsub\s*\('),
        (1856, r'\bcase\s+1856\s*:\s*emit_vsat_addsub\s*\('),
        (1920, r'\bcase\s+1920\s*:\s*emit_vsat_addsub\s*\('),
        (142,  r'\bcase\s+142\s*:\s*emit_vpk_h2b_sat\s*\('),
        (270,  r'\bcase\s+270\s*:\s*emit_vpk_h2b_sat\s*\('),
        (398,  r'\bcase\s+398\s*:\s*emit_vpk_h2b_sat\s*\('),
        (206,  r'\bcase\s+206\s*:\s*emit_vpk_w2h_sat\s*\('),
        (334,  r'\bcase\s+334\s*:\s*emit_vpk_w2h_sat\s*\('),
        (462,  r'\bcase\s+462\s*:\s*emit_vpk_w2h_sat\s*\('),
    )
    for xo, pattern in sat_native_routes:
        if not re.search(pattern, block):
            sys.stderr.write(
                "ALTIVEC-XO-GUARD: FAIL -- #1260/#36 requires XO %d to lower via "
                "emit_vsat_addsub()/emit_vpk_*_sat() so sticky VSCR[SAT] stays recorded\n" % xo
            )
            sys.exit(1)

    print("ALTIVEC-XO-GUARD: OK (%d vxo cases, all decodable; %d VX/VXR decode XOs; #1260/#36 native-sat=%d)"
          % (len(vxo_cases), len(vx_xos), len(sat_native_routes)))
    sys.exit(0)


if __name__ == "__main__":
    main()
