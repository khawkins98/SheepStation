#!/usr/bin/env python3
"""FEX InstCountCI-style golden AArch64 JIT codegen regression gate (Wave 2 GO #5).

Inspired by FEX-Emu InstCountCI (Sonicadvance1 and contributors, MIT).

Drives the real `SheepShaver` binary (`NS_TEST_JIT=1`, `NS_TEST_JIT_CODEGEN_ONLY=1|xlate`,
`NS_JIT_DUMP_ARM64=0x10004000`, `NS_TEST_HEX_FILE=...`) -- NOT `rom-harness` -- so BOTH
flat and XLATE memory codegen paths (including hoisted MSR/TLB, lmw/stmw, and 128-bit
lvx/stvx) are covered offline in <5s.

Hard gate fields per entry in `SheepShaver/jit-test/jit-codegen.json`:
  - hot_insns  : count of emitted AArch64 words before cold tails
  - cold_insns : count of emitted AArch64 words in cold tails
  - norm_words : normalized 32-bit AArch64 instruction words (hex strings)

Normalization reuses `jit_emit_digest_normalise()` rules from `ppc-jit.cpp`
(MOVN/MOVZ/MOVK imm16, B/BL imm26, ADR/ADRP immlo+immhi) plus ADRP-paired
unshifted ADD/LDR/STR uimm12 page-offset masking so symbol address shifts and
ASLR never cause false failures while preserving intra-block offsets and constants.

Capstone is strictly optional (used only to annotate human-readable diffs when
installed; never a hard dependency and never affects pass/fail or JSON output).
"""

from __future__ import annotations

import argparse
import difflib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_BINARY = REPO_ROOT / "SheepShaver" / "src" / "Unix" / "SheepShaver"
DEFAULT_GOLDEN = REPO_ROOT / "SheepShaver" / "jit-test" / "jit-codegen.json"
TEST_PC_HEX = "10004000"

VECTOR_HDR_RE = re.compile(r"^=== VECTOR (\S+) ===$")
DUMP_HDR_RE = re.compile(
    r"^\[JIT-DUMP-ARM64\]\s+ppc=([0-9a-fA-F]+)\.\.([0-9a-fA-F]+)\s+"
    r"code=\S+\s+bytes=(\d+)\s+insns=(\d+)"
    r"(?:\s+hot=(\d+)\s+cold=(\d+))?"
)
WORD_LINE_RE = re.compile(r"^\s+\+[0-9a-fA-F]+:\s+((?:[0-9a-fA-F]{8}\s*)+)$")


def normalise_a64_word(word: int, prev_adrp_rd: int | None = None) -> tuple[int, int | None]:
    """Normalize one AArch64 instruction word for deterministic codegen gating.

    Matches `jit_emit_digest_normalise()` in `ppc-jit.cpp` plus ADRP-paired
    page-offset masking for ASLR and linker-layout invariance.
    """
    w = word & 0xFFFFFFFF
    # MOVN / MOVZ / MOVK (32-bit and 64-bit): mask imm16 (bits 20:5)
    if (w & 0x1F800000) == 0x12800000:
        return (w & ~(0xFFFF << 5)), None
    # Unconditional B / BL: mask imm26 (bits 25:0)
    if (w & 0x7C000000) == 0x14000000:
        return (w & 0xFC000000), None
    # ADR / ADRP: mask immlo (bits 30:29) + immhi (bits 23:5)
    if (w & 0x1F000000) == 0x10000000:
        is_adrp = (w & 0x80000000) != 0
        return (w & 0x9F00001F), ((w & 0x1F) if is_adrp else None)

    # ADRP-paired unshifted page-offset ADD / LDR / STR: mask uimm12 (bits 21:10)
    if prev_adrp_rd is not None:
        rn = (w >> 5) & 0x1F
        if rn == prev_adrp_rd:
            # ADD (immediate, 64-bit, sh=0): 0x91000000
            if (w & 0xFFC00000) == 0x91000000:
                return (w & ~(0xFFF << 10)), None
            # Unsigned-offset load/store (scalar or SIMD): bits[29:24] == 0b111001
            if (w & 0x3B000000) == 0x39000000:
                return (w & ~(0xFFF << 10)), None

    return w, None


def normalise_a64_words(words: list[int]) -> list[str]:
    """Normalize a sequence of raw 32-bit AArch64 words into hex strings."""
    out: list[str] = []
    prev_adrp_rd: int | None = None
    for w in words:
        nw, prev_adrp_rd = normalise_a64_word(w, prev_adrp_rd)
        out.append(f"{nw:08x}")
    return out


def parse_batch_dump(stderr_text: str, target_pc: str = TEST_PC_HEX) -> dict[str, dict[str, Any]]:
    """Parse `=== VECTOR <name> ===` + `[JIT-DUMP-ARM64]` blocks from batch stderr."""
    want_pc = target_pc.lower().lstrip("0x")
    results: dict[str, dict[str, Any]] = {}
    cur_vec: str | None = None
    in_dump = False
    cur_words: list[int] = []
    cur_hot: int | None = None
    cur_cold: int | None = None
    cur_ppc_insns: int = 0

    def _finish_dump() -> None:
        nonlocal in_dump, cur_words, cur_hot, cur_cold, cur_ppc_insns
        if in_dump and cur_vec is not None and cur_vec not in results:
            total = len(cur_words)
            hot = cur_hot if cur_hot is not None else total
            cold = cur_cold if cur_cold is not None else (total - hot)
            results[cur_vec] = {
                "ppc_insns": cur_ppc_insns,
                "hot_insns": hot,
                "cold_insns": cold,
                "raw_words": list(cur_words),
                "norm_words": normalise_a64_words(cur_words),
            }
        in_dump = False
        cur_words = []
        cur_hot = None
        cur_cold = None
        cur_ppc_insns = 0

    for line in stderr_text.splitlines():
        vm = VECTOR_HDR_RE.match(line)
        if vm:
            _finish_dump()
            cur_vec = vm.group(1)
            continue

        if cur_vec is None:
            continue

        dm = DUMP_HDR_RE.match(line)
        if dm:
            _finish_dump()
            if dm.group(1).lower() == want_pc and cur_vec not in results:
                in_dump = True
                cur_ppc_insns = int(dm.group(4))
                cur_hot = int(dm.group(5)) if dm.group(5) is not None else None
                cur_cold = int(dm.group(6)) if dm.group(6) is not None else None
            continue

        if in_dump:
            wm = WORD_LINE_RE.match(line)
            if wm:
                cur_words.extend(int(tok, 16) for tok in wm.group(1).split())
            else:
                _finish_dump()

    _finish_dump()
    return results


def try_disasm_a64(hex_words: list[str], allow_capstone: bool = True) -> list[str]:
    """Optionally disassemble normalized AArch64 hex words with capstone if installed."""
    if not allow_capstone:
        return [f"0x{w}" for w in hex_words]
    try:
        import capstone  # type: ignore
    except Exception:
        return [f"0x{w}" for w in hex_words]

    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    lines: list[str] = []
    for idx, hw in enumerate(hex_words):
        raw = struct.pack("<I", int(hw, 16))
        insns = list(md.disasm(raw, idx * 4))
        if insns:
            ins = insns[0]
            op_s = f" {ins.op_str}" if ins.op_str else ""
            lines.append(f"{hw}  {ins.mnemonic}{op_s}")
        else:
            lines.append(f"{hw}  .word 0x{hw}")
    return lines


def compile_batch(
    binary: Path,
    entries: list[dict[str, Any]],
    mode: str,
    timeout_s: float = 30.0,
) -> dict[str, dict[str, Any]]:
    """Compile a batch of entries in one SheepShaver invocation (`flat` or `xlate`)."""
    if not entries:
        return {}
    if mode not in ("flat", "xlate"):
        raise ValueError(f"Unsupported mode: {mode}")

    with tempfile.NamedTemporaryFile("w", prefix=f"jit-codegen-{mode}-", suffix=".tsv", delete=False) as tf:
        batch_path = Path(tf.name)
        for ent in entries:
            tf.write(f"{ent['name']}\t{ent['ppc_hex']}\n")

    try:
        env = os.environ.copy()
        # Strip all caller NS_* knobs (including NS_ICOUNT_EXACT, NS_NK_INTEGRITY,
        # NS_ALTIVEC_*, NS_XLATE_*, NS_JIT_*, NS_TEST_*, NS_USE_JIT) so ambient shell
        # overrides cannot perturb the shipping default compiler configuration.
        for k in list(env.keys()):
            if k.startswith("NS_"):
                del env[k]
        env["NS_TEST_JIT"] = "1"
        env["NS_TEST_JIT_CODEGEN_ONLY"] = "xlate" if mode == "xlate" else "1"
        env["NS_JIT_DUMP_ARM64"] = f"0x{TEST_PC_HEX}"
        env["NS_TEST_HEX_FILE"] = str(batch_path)
        # Golden snapshots record the shipping default `clamp` guest-clock prologue
        # (`ns_guest_clock_armed()`), whereas NS_TEST_HEX* defaults unset NS_GUEST_CLOCK to `host`.
        env["NS_GUEST_CLOCK"] = "clamp"

        proc = subprocess.run(
            [str(binary)],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=timeout_s,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"SheepShaver ({mode} batch) exited with rc={proc.returncode}:\n{proc.stderr[-2000:]}"
            )
        parsed = parse_batch_dump(proc.stderr, TEST_PC_HEX)
        missing = [e["name"] for e in entries if e["name"] not in parsed]
        if missing:
            raise RuntimeError(
                f"Missing [JIT-DUMP-ARM64] for {len(missing)} {mode} entries: {missing[:10]}"
            )
        return parsed
    finally:
        try:
            batch_path.unlink()
        except OSError:
            pass


def compare_entry(
    expected: dict[str, Any],
    actual: dict[str, Any],
    allow_capstone: bool = True,
) -> list[str]:
    """Compare one golden entry against compiled output; return diff lines (empty = pass)."""
    diffs: list[str] = []
    exp_hot = expected.get("hot_insns")
    exp_cold = expected.get("cold_insns")
    exp_words = expected.get("norm_words")
    act_hot = actual["hot_insns"]
    act_cold = actual["cold_insns"]
    act_words = actual["norm_words"]

    if exp_hot == act_hot and exp_cold == act_cold and exp_words == act_words:
        return diffs

    diffs.append(
        f"MISMATCH {expected['name']} [{expected.get('mode', 'flat')}/{expected.get('category', '?')}]: "
        f"hot {exp_hot} -> {act_hot} ({act_hot - (exp_hot or 0):+d}), "
        f"cold {exp_cold} -> {act_cold} ({act_cold - (exp_cold or 0):+d}), "
        f"total {len(exp_words or [])} -> {len(act_words)}"
    )
    old_lines = try_disasm_a64(exp_words or [], allow_capstone=allow_capstone)
    new_lines = try_disasm_a64(act_words, allow_capstone=allow_capstone)
    udiff = list(
        difflib.unified_diff(old_lines, new_lines, fromfile="golden", tofile="actual", lineterm="", n=2)
    )
    diffs.extend(f"  {l}" for l in udiff[:40])
    if len(udiff) > 40:
        diffs.append(f"  ... ({len(udiff) - 40} more diff lines)")
    return diffs


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Golden AArch64 JIT codegen regression gate (GO #5)")
    ap.add_argument("--binary", type=Path, default=DEFAULT_BINARY, help="Path to SheepShaver binary")
    ap.add_argument("--json", type=Path, default=DEFAULT_GOLDEN, help="Path to jit-codegen.json")
    ap.add_argument("--update", action="store_true", help="Update golden expectations in-place")
    ap.add_argument("--filter", default="", help="Substring filter on entry names")
    ap.add_argument("--no-capstone", action="store_true", help="Disable optional capstone diff annotations")
    args = ap.parse_args(argv)

    if not args.binary.exists():
        print(f"ERROR: SheepShaver binary not found: {args.binary}", file=sys.stderr)
        return 2
    if not args.json.exists():
        print(f"ERROR: Golden file not found: {args.json}", file=sys.stderr)
        return 2

    t0 = time.monotonic()
    doc = json.loads(args.json.read_text())
    all_entries: list[dict[str, Any]] = doc["entries"]
    selected = [e for e in all_entries if not args.filter or args.filter in e["name"]]
    if not selected:
        print(f"ERROR: --filter '{args.filter}' matched 0 entries", file=sys.stderr)
        return 2

    flat_entries = [e for e in selected if e.get("mode", "flat") == "flat"]
    xlate_entries = [e for e in selected if e.get("mode") == "xlate"]

    actuals: dict[str, dict[str, Any]] = {}
    actuals.update(compile_batch(args.binary, flat_entries, "flat"))
    actuals.update(compile_batch(args.binary, xlate_entries, "xlate"))

    elapsed = time.monotonic() - t0
    allow_cap = not args.no_capstone

    if args.update:
        changed = 0
        for ent in selected:
            act = actuals[ent["name"]]
            old_hot = ent.get("hot_insns")
            old_cold = ent.get("cold_insns")
            old_words = ent.get("norm_words")
            if old_hot != act["hot_insns"] or old_cold != act["cold_insns"] or old_words != act["norm_words"]:
                changed += 1
                print(
                    f"UPDATED {ent['name']}: hot {old_hot} -> {act['hot_insns']}, "
                    f"cold {old_cold} -> {act['cold_insns']}"
                )
            ent["hot_insns"] = act["hot_insns"]
            ent["cold_insns"] = act["cold_insns"]
            ent["norm_words"] = act["norm_words"]
        args.json.write_text(json.dumps(doc, indent=2) + "\n")
        print(
            f"Updated {changed}/{len(selected)} entries in {args.json} "
            f"(flat={len(flat_entries)}, xlate={len(xlate_entries)}) in {elapsed:.2f}s"
        )
        return 0

    failures = 0
    total_hot = 0
    total_cold = 0
    for ent in selected:
        act = actuals[ent["name"]]
        total_hot += act["hot_insns"]
        total_cold += act["cold_insns"]
        diffs = compare_entry(ent, act, allow_capstone=allow_cap)
        if diffs:
            failures += 1
            for line in diffs:
                print(line, file=sys.stderr)

    if failures:
        print(
            f"FAIL: {failures}/{len(selected)} codegen golden entries diverged in {elapsed:.2f}s "
            f"(re-run with --update if intentional)",
            file=sys.stderr,
        )
        return 1

    print(
        f"PASS: {len(selected)}/{len(selected)} codegen golden vectors matched "
        f"(flat={len(flat_entries)}, xlate={len(xlate_entries)}, "
        f"total_hot={total_hot}, total_cold={total_cold}) in {elapsed:.2f}s"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
