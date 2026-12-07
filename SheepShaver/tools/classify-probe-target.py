#!/usr/bin/env python3
"""classify-probe-target.py -- tell you which probe an address needs, by disassembling its bytes.

The recurring trap: NS_PROBE_PC / NS_M18_DECODE_TRACE fire at PPC JIT-block-entry, so they are
BLIND to 68k code (runs in the DR/interpreter) and to interpreted PPC (NK cold-init). A "0 hits"
from them on such a target is a FALSE NEGATIVE, not an absence -- this has cost multiple hours
of oscillation (e.g. the 2026-07-16 'pwpc' a-vs-b: 0x5000f2b0/0x50010010 are 68k, so every
"descent never fires" via NS_PROBE_PC was a blind-probe artifact).

The address-prefix heuristic is unreliable (0x5000f2b0 = 68k, 0x500e2544 = native PPC -- same
prefix). The reliable signal is the BYTES. This classifies them and recommends the probe.

Usage:
    classify-probe-target.py 0x5000f2b0 [--rom /path/to/decompressed_rom.bin]
    classify-probe-target.py 0x500e2544 0x50010010 0x5000f6f0     # several at once

Get a decompressed ROM dump first if you don't have one:
    SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label dump-rom \
      --setenv 'NS_DUMP_ROM=/path/to/unique-rom-dec.bin'

Requires: pip install capstone
"""
import argparse
import os
import sys

ROM_BASE = 0x50000000
DEFAULT_ROM = os.environ.get("NS_ROM_DUMP", "/tmp/rom_dec.bin")

try:
    import capstone
except ImportError:
    sys.exit("need capstone: pip install capstone")


def _score_68k(md68, code, base):
    """Heuristic: does this look like a real 68k routine leader? Strong tells = link.w a6 / movem.l."""
    try:
        insns = list(md68.disasm(code, base))
    except Exception:
        return 0, []
    if not insns:
        return 0, []
    score = 0
    first = insns[0].mnemonic.lower()
    # classic 68k routine prologues
    if first in ("link", "movem", "moveq", "move", "lea", "cmp", "bra", "jsr", "bsr", "tst"):
        score += 2
    if code[:2] == b"\x4e\x56":   # link.w a6
        score += 4
    if code[:2] == b"\x48\xe7":   # movem.l -(sp)
        score += 4
    if code[:2] in (b"\x61\xff", b"\x60\xff"):  # bsr.l / bra.l
        score += 3
    score += min(len(insns), 4)   # decoded cleanly = plausible
    return score, insns


def _score_ppc(mdppc, code, base):
    """Heuristic: native PPC leader tells = mflr / stwu / stmw / mfspr."""
    try:
        insns = list(mdppc.disasm(code, base))
    except Exception:
        return 0, []
    if not insns:
        return 0, []
    score = 0
    first = insns[0].mnemonic.lower()
    if first in ("mflr", "stwu", "stmw", "mfspr", "stw", "mr", "lwz", "addi", "li", "b", "bl"):
        score += 2
    # mflr r0 = 7c 08 02 a6 ; stwu r1 = 94 21 ; stmw = bx
    if code[:4] == b"\x7c\x08\x02\xa6":     # mflr r0
        score += 5
    if code[:2] == b"\x94\x21":             # stwu r1,-x(r1)
        score += 4
    if code[0] & 0xfc == 0xbc:              # stmw
        score += 3
    score += min(len(insns), 4)
    return score, insns


def classify(addr, rom):
    off = addr - ROM_BASE
    if off < 0 or off + 16 > len(rom):
        return addr, "OUT-OF-ROM", "address not in the decompressed ROM image (arena/RAM? use paged-read + r24 stream)", []
    code = rom[off:off + 16]
    md68 = capstone.Cs(capstone.CS_ARCH_M68K, capstone.CS_MODE_M68K_040)
    mdppc = capstone.Cs(capstone.CS_ARCH_PPC, capstone.CS_MODE_BIG_ENDIAN | capstone.CS_MODE_32)
    s68, i68 = _score_68k(md68, code, addr)
    sppc, ippc = _score_ppc(mdppc, code, addr)
    if s68 > sppc:
        world = "68k"
        rec = ("NS_PROBE_68K / the DR r24 stream / disasm -- "
               "NS_PROBE_PC & DECODE_TRACE are BLIND here (they only see PPC JIT block-entry)")
        insns = i68
    elif sppc > s68:
        world = "PPC-native"
        rec = ("NS_PROBE_PC / DECODE_TRACE -- BUT if this address runs interpreted (NK cold-init "
               "in PPC_DECODE_CACHE), NS_PROBE_PC is still blind; DECODE_TRACE self-reports LIVE/dead")
        insns = ippc
    else:
        world = "AMBIGUOUS"
        rec = "bytes disassemble plausibly as both -- read the surrounding routine / caller to decide"
        insns = i68 or ippc
    return addr, world, rec, insns


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("addrs", nargs="+", help="guest address(es), e.g. 0x5000f2b0")
    ap.add_argument("--rom", default=DEFAULT_ROM, help=f"decompressed ROM dump (default {DEFAULT_ROM})")
    a = ap.parse_args()
    if not os.path.exists(a.rom):
        sys.exit(f"ROM dump not found: {a.rom}\n  make one with an explicit slot profile:\n"
                 f"  SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline "
                 f"--label dump-rom --setenv 'NS_DUMP_ROM={a.rom}'")
    rom = open(a.rom, "rb").read()
    rc = 0
    for s in a.addrs:
        addr = int(s, 0)
        addr, world, rec, insns = classify(addr, rom)
        tag = {"68k": "⚠ 68k", "PPC-native": "PPC", "AMBIGUOUS": "⚠ AMBIGUOUS",
               "OUT-OF-ROM": "⚠ OUT-OF-ROM"}.get(world, world)
        print(f"0x{addr:08x}  [{tag}]  -> use: {rec}")
        for ins in insns[:3]:
            print(f"             {ins.mnemonic:8} {ins.op_str}")
        if world in ("68k", "AMBIGUOUS", "OUT-OF-ROM"):
            rc = 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
