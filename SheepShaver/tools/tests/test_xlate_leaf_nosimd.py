#!/usr/bin/env python3
"""#36 Item 10.2b: Verify the Tier-1 XLATE JIT miss leaf fast-fill symbol
(`ns_xlate_jit_leaf_fill`) contains ZERO FP/SIMD/FPCR/FPSR instructions and
ZERO external function calls (pure `-mgeneral-regs-only` leaf).

Why this matters:
`ns_xlate_jit_miss_stub` skips saving/restoring Q0-Q31 (512 B) and FPCR/FPSR
before calling `ns_xlate_jit_leaf_fill`. Any FP/SIMD instruction or extern call
inside `ns_xlate_jit_leaf_fill` would silently corrupt live JIT V8..V31 / FPCR /
FPSR state.

This test inspects:
1. `SheepShaver/src/Unix/obj/ns_xlate_jit_leaf.o` (every symbol in the TU)
2. `SheepShaver/src/Unix/SheepShaver` (`_ns_xlate_jit_leaf_fill` / `ns_xlate_jit_leaf_fill`)
3. A negative self-test compiling a tiny NEON/FP function without
   `-mgeneral-regs-only` to prove the scanner fails loudly when SIMD is present.
"""

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

# Match any AArch64 FP/SIMD register token (v0..v31, q0..q31, d0..d31, s0..s31,
# h0..h31, b0..b31) or FPCR/FPSR system register in objdump operands/mnemonics.
SIMD_FP_RE = re.compile(
    r"(?:^|[\s,\[\{])(?:[vqdshb](?:[0-9]|[12][0-9]|3[01])(?:\.[0-9]*[bhsdq])?|fpcr|fpsr)(?:$|[\s,\]\}!])",
    re.IGNORECASE,
)

# Match any function call instruction (bl, blr, blraa, blrab, etc.) or tail-call
# branch targeting an external symbol (e.g., `b 0x... <_memset>`).
CALL_MNEMONIC_RE = re.compile(r"^\s*[0-9a-f]+:\s+[0-9a-f]+\s+(bl|blr|blraa|blrab|blraaz|blrabz)\b", re.IGNORECASE)
EXTERNAL_BRANCH_RE = re.compile(
    r"^\s*[0-9a-f]+:\s+[0-9a-f]+\s+b(?:\.[a-z]+)?\s+.*<([^>]+)>",
    re.IGNORECASE,
)
# GNU ld (--fix-cortex-a53-843419 on AArch64 Linux) replaces a page-crossing
# load/store with a direct branch to a synthetic linker veneer named
# `e843419@<hex>_<hex>_<hex>`. `@` is invalid in C/assembly identifiers so it
# cannot mask any C symbol call; only permitted on the linked binary scan.
LD_A53_843419_VENEER_RE = re.compile(
    r"^e843419@[0-9a-f]+_[0-9a-f]+_[0-9a-f]+$",
    re.IGNORECASE,
)
RELOC_BRANCH_RE = re.compile(
    r"^\s*[0-9a-f]+:\s+(?:ARM64_RELOC_BRANCH26|R_AARCH64_(?:CALL|JUMP)26)\s+(\S+)",
    re.IGNORECASE,
)
INSN_LINE_RE = re.compile(r"^\s*[0-9a-f]+:\s+[0-9a-f]+\s+([a-z0-9._]+)(.*)$", re.IGNORECASE)
SYM_HEADER_RE = re.compile(r"^[0-9a-f]+\s+<([^>]+)>:\s*$")


def disassemble_symbol(path: Path, symbol: str | None, with_relocs: bool = False) -> list[str]:
    base = ["objdump", "-d"]
    if with_relocs:
        base.append("-r")
    if symbol is None:
        proc = subprocess.run(base + [str(path)], capture_output=True, text=True, check=False, timeout=30)
        if proc.returncode != 0:
            raise RuntimeError(f"objdump failed ({proc.returncode}): {proc.stderr.strip()}")
        return proc.stdout.splitlines()
    for flag in (f"--disassemble-symbols={symbol}", f"--disassemble={symbol}"):
        proc = subprocess.run(base + [flag, str(path)], capture_output=True, text=True, check=False, timeout=30)
        if proc.returncode == 0:
            return proc.stdout.splitlines()
    raise RuntimeError(f"objdump failed ({proc.returncode}): {proc.stderr.strip()}")


def scan_disassembly(
    lines: list[str],
    allowed_symbol_prefixes: tuple[str, ...],
    allow_ld_a53_veneer: bool = False,
) -> tuple[int, list[str]]:
    insn_count = 0
    violations: list[str] = []
    cur_sym = ""
    for raw in lines:
        sm = SYM_HEADER_RE.match(raw)
        if sm:
            cur_sym = sm.group(1)
            continue
        rm = RELOC_BRANCH_RE.match(raw)
        if rm:
            violations.append(f"[{cur_sym}] forbidden branch/call relocation to {rm.group(1)}: {raw.strip()}")
            continue
        im = INSN_LINE_RE.match(raw)
        if not im:
            continue
        insn_count += 1
        mnemonic = im.group(1)
        rest = im.group(2)
        # Strip trailing objdump annotation comments (`// ...` or `; ...`) before
        # checking register tokens, while keeping `<sym>` for branch target checks.
        operands = re.split(r"//|;", rest, maxsplit=1)[0]
        if SIMD_FP_RE.search(operands) or mnemonic.lower().startswith(("f", "scvtf", "ucvtf")):
            # Exclude integer-only mnemonics that happen to start with 'f' if any exist;
            # on AArch64 all 'f*' mnemonics are FP/SIMD.
            violations.append(f"[{cur_sym}] FP/SIMD/FPCR/FPSR instruction: {raw.strip()}")
        if CALL_MNEMONIC_RE.match(raw):
            violations.append(f"[{cur_sym}] forbidden call instruction: {raw.strip()}")
        bm = EXTERNAL_BRANCH_RE.match(raw)
        if bm:
            target = bm.group(1).split("+", 1)[0]
            allowed = any(target.startswith(p) for p in allowed_symbol_prefixes)
            if not allowed and allow_ld_a53_veneer and LD_A53_843419_VENEER_RE.match(target):
                allowed = True
            if not allowed:
                violations.append(f"[{cur_sym}] external branch target <{bm.group(1)}>: {raw.strip()}")
    return insn_count, violations


def find_symbol_name(binary: Path) -> str:
    proc = subprocess.run(["nm", "-g", str(binary)], capture_output=True, text=True, check=False, timeout=30)
    if proc.returncode != 0:
        raise RuntimeError(f"nm failed ({proc.returncode}): {proc.stderr.strip()}")
    for line in proc.stdout.splitlines():
        parts = line.split()
        if parts and parts[-1] in ("_ns_xlate_jit_leaf_fill", "ns_xlate_jit_leaf_fill"):
            return parts[-1]
    raise RuntimeError(f"ns_xlate_jit_leaf_fill symbol not found in {binary}")


def run_negative_selftest() -> None:
    """Prove the scanner turns RED on an object compiled with FP/NEON or extern calls."""
    with tempfile.TemporaryDirectory(prefix="xlate-leaf-nosimd-") as td:
        src = Path(td) / "bad_leaf.c"
        obj = Path(td) / "bad_leaf.o"
        src.write_text(
            "double bad_fp(double a, double b) { return a + b; }\n"
            "extern void ext_fn(void);\n"
            "void bad_call(void) { ext_fn(); }\n"
        )
        subprocess.run(["cc", "-O2", "-c", str(src), "-o", str(obj)], check=True, timeout=30)
        lines = disassemble_symbol(obj, None, with_relocs=True)
        n, viols = scan_disassembly(lines, ("_bad_", "bad_"))
        assert n > 0, "negative self-test disassembled 0 instructions"
        has_fp = any("FP/SIMD" in v for v in viols)
        has_call = any("call" in v or "branch" in v for v in viols)
        if not (has_fp and has_call):
            raise AssertionError(f"negative self-test failed to catch FP+call: {viols}")

    veneer_lines = [
        "000000000052d000 <ns_xlate_jit_leaf_fill>:",
        "  52d004:\t140000cd \tb\t52d338 <e843419@00b1_00001c1e_304>",
    ]
    _, v_disallowed = scan_disassembly(
        veneer_lines, ("ns_xlate_jit_leaf_fill",), allow_ld_a53_veneer=False
    )
    if not any("e843419@00b1_00001c1e_304" in v for v in v_disallowed):
        raise AssertionError(f"self-test expected veneer failure when disallowed: {v_disallowed}")

    _, v_allowed = scan_disassembly(
        veneer_lines, ("ns_xlate_jit_leaf_fill",), allow_ld_a53_veneer=True
    )
    if v_allowed:
        raise AssertionError(f"self-test expected veneer pass when allowed, got: {v_allowed}")

    ext_branch_lines = [
        "000000000052d000 <ns_xlate_jit_leaf_fill>:",
        "  52d004:\t140000cd \tb\t52d338 <memset>",
    ]
    _, v_ext = scan_disassembly(
        ext_branch_lines, ("ns_xlate_jit_leaf_fill",), allow_ld_a53_veneer=True
    )
    if not any("<memset>" in v for v in v_ext):
        raise AssertionError(f"self-test expected <memset> branch failure even with veneer flag: {v_ext}")

    veneer_call_lines = [
        "000000000052d000 <ns_xlate_jit_leaf_fill>:",
        "  52d004:\t940000cd \tbl\t52d338 <e843419@00b1_00001c1e_304>",
    ]
    _, v_call = scan_disassembly(
        veneer_call_lines, ("ns_xlate_jit_leaf_fill",), allow_ld_a53_veneer=True
    )
    if not any("forbidden call" in v for v in v_call):
        raise AssertionError(f"self-test expected bl call failure even with veneer flag: {v_call}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    root = Path(__file__).resolve().parents[2]
    ap.add_argument("--obj", type=Path, default=root / "src/Unix/obj/ns_xlate_jit_leaf.o")
    ap.add_argument("--binary", type=Path, default=root / "src/Unix/SheepShaver")
    args = ap.parse_args()

    run_negative_selftest()

    if not args.obj.is_file():
        print(f"FAIL: missing object {args.obj}", file=sys.stderr)
        return 1
    obj_lines = disassemble_symbol(args.obj, None, with_relocs=True)
    obj_insns, obj_viols = scan_disassembly(
        obj_lines, ("_ns_xlate_jit_leaf_fill", "ns_xlate_jit_leaf_fill", "ltmp", ".L")
    )
    if obj_insns < 10:
        print(f"FAIL: unexpected tiny disassembly ({obj_insns} insns) in {args.obj}", file=sys.stderr)
        return 1
    if obj_viols:
        print(f"FAIL: violations in {args.obj}:", file=sys.stderr)
        for v in obj_viols:
            print(f"  {v}", file=sys.stderr)
        return 1

    if not args.binary.is_file():
        print(f"FAIL: missing binary {args.binary}", file=sys.stderr)
        return 1
    sym = find_symbol_name(args.binary)
    bin_lines = disassemble_symbol(args.binary, sym)
    bin_insns, bin_viols = scan_disassembly(bin_lines, (sym,), allow_ld_a53_veneer=True)
    if bin_insns < 10:
        print(f"FAIL: unexpected tiny disassembly ({bin_insns} insns) for {sym} in {args.binary}", file=sys.stderr)
        return 1
    if bin_viols:
        print(f"FAIL: violations for {sym} in {args.binary}:", file=sys.stderr)
        for v in bin_viols:
            print(f"  {v}", file=sys.stderr)
        return 1

    print(
        f"test_xlate_leaf_nosimd: PASS (obj={obj_insns} insns, binary {sym}={bin_insns} insns, "
        f"0 FP/SIMD/FPCR/FPSR, 0 extern calls, negative self-test RED as required)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
