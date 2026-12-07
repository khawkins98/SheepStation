#!/usr/bin/env python3
"""kdp-layout.py — print the canonical NanoKernel KDP / ECB cell map for a given base.

WHY THIS EXISTS (a lesson, 2026-06-17): the KDP base has TWO easily-confused values —
the canonical KDP = HTAB-0x2000 (= what SPRG0 holds), and the HTAB top itself (SDR1 &
0xFFFF0000). Reading `[KDP-8]` at HTAB-8 instead of (HTAB-0x2000)-8 is a 0x2000-off error
that cost a wrong "blue task not wired" conclusion. Feed this tool your SDR1 (or SPRG0, or
KDP) and it prints the *correct* absolute address of every named cell, plus the forge-vs-live
duality, so you read the right cell the first time.

Usage:
  kdp-layout.py --sdr1 0x1fe0001f      # live: derives KDP = (SDR1 & ~0xffff) - 0x2000
  kdp-layout.py --sprg0 0x1fdfe000     # SPRG0 *is* the canonical KDP base
  kdp-layout.py --kdp 0x1fdfe000       # KDP base directly
  kdp-layout.py                        # both canonical bases: live (from a typical SDR1) + forge

Then read a cell live with the (engine-blind-proof) reader, e.g.:
  ss-slot-boot.sh ... --env 'NS_M18_PAGED_READ=0x1fdfdff8:1'     # decimal word count
Convention + cell provenance: docs/dev/AGENT-CONTEXT.md (probe-ready constants),
SheepShaver/docs/DIAGNOSTICS.md, docs/newworld-boot/memory-map.md.
Sibling tool: tools/addr.py — address-SPACE conversion (ROM/RAM/lowmem/NATMEM), for when
you're unsure which space an address is in. This tool does KDP-RELATIVE cell offsets.
"""
import argparse, sys

# (offset, name, note). Offsets are KDP-relative. Negative = below the base.
# Provenance: docs/dev/AGENT-CONTEXT.md lines ~198-227 + the 2026-06 dr68k investigation.
KDP_CELLS = [
    (-0x008, "[KDP-8] System/current-task ptr", "the 'blue' TASK; ALSO the dispatcher current-task ptr"),
    (-0x118, "[KDP-0x118] resched-pending flag", "refuted as the dr68k gate (cleared check)"),
    (-0x900, "[KDP-0x900] SCC/Zilog-8530 console base", "=0 by design (no SCC hw) — NOT a run-queue"),
    (-0x970, "[KDP-0x970] RDYQ ready-bitmask", "cntlzw -> highest prio; bit = 0x80000000>>prio"),
    (-0x9f0, "[KDP-0x9f0] RDYQ queue heads", "'RDYQ' tag 0x52445951"),
    (+0x360, "[KDP+0x360] NK exception vector table base", "VecBaseSystem[48]"),
    (+0x374, "[KDP+0x374] EXT vector", "NK-published (e.g. 0x50314880)"),
    (+0x37c, "[KDP+0x37c] PROGRAM vector (FE1F)", "NK-published (e.g. 0x50314700)"),
    (+0x384, "[KDP+0x384] DEC vector", "NK-published (e.g. 0x50313200)"),
    (+0x390, "[KDP+0x390] SC (syscall) vector", "NK-published (e.g. 0x50314ac0)"),
    (+0x634, "[KDP+0x634] EDPPtr (EmulatorData page)", "live e.g. 0x1fdff000"),
    (+0x638, "[KDP+0x638] ConfigInfoPtr", "ConfigInfo base"),
    (+0x654, "[KDP+0x654] SysContextPtr (lo)", "-> blue ContextBlock"),
    (+0x658, "[KDP+0x658] SysContextPtr", "= blue CB, e.g. 0x1fdff100 = EDP+0x100"),
    (+0xf2c, "[KDP+0xf2c] NK scheduler TimebaseSpeed", "tb-freq / DEC cadence"),
    (+0xfd0, "[KDP+0xfd0] NK PIC descriptor", "ROM interrupt dispatch"),
    (+0x1074, "[KDP+0x1074] Execute68k dispatch-table", "e.g. 0x50480000"),
    (+0x1078, "[KDP+0x1078] Execute68k emulator-code", "e.g. 0x50460000"),
]

# ECB / ContextBlock cells, relative to the CB base (= the [KDP+0x658] SysContextPtr value).
# The dr68k=0 root: TWO launch encodings live on the SAME CB and read DIFFERENT fields.
CB_CELLS = [
    (+0x84, "CB FaultSrcPC+4  [rfi encoding]", "InitEmulator-written; real Start68k rfi's off this"),
    (+0x94, "CB FaultSrcR3+4  [rfi encoding]", "= ConfigInfo.LA_EmulatorData -> r24 source"),
    (+0x9c, "CB FaultSrcR4+4  [rfi encoding]", "= LA_DispatchTable"),
    (+0xfc, "CB.PC            [bctr encoding]", "set by a clone (e.g. 0x5046f900); OUR dispatch reads this"),
    (+0x11c, "CB launch r3     [bctr encoding]", "=0 in our boot -> r24=0 (dr68k=0 keystone)"),
]

FORGE_KDP = 0x68ffe000   # cpu_emulation.h:43 KERNEL_DATA_BASE (paravirtual seed; FIXED)
FORGE_ECB = 0x68fff000

def arena(addr):
    """Classify an address by NanoKernel arena. THE #1 dispatch-probe false-positive source
    this session: a probe fired on a FORGE CB (0x68ffxxxx) and was read as the live task.
    At any dispatch/CB probe, classify r6 (the CB ptr) before trusting the hit."""
    if 0x68000000 <= addr < 0x6a000000: return "FORGE (paravirtual seed; NOT the live task — a hit here ≠ blue)"
    if 0x1fd00000 <= addr < 0x20000000: return "LIVE (the real three-gate arena — blue's CB lives here)"
    if 0x10000000 <= addr < 0x1fd00000: return "mainRAM (below the live KDP/HTAB)"
    if 0x50000000 <= addr < 0x50500000: return "ROM (static NK image)"
    if 0x00f00000 <= addr < 0x01000000: return "reloc'd NK (live exec image, static-0x4f400000)"
    return "other"

def derive_kdp(args):
    if args.kdp is not None:   return args.kdp, "given KDP base"
    if args.sprg0 is not None: return args.sprg0, "SPRG0 (= canonical KDP base)"
    if args.sdr1 is not None:  return (args.sdr1 & 0xFFFF0000) - 0x2000, f"derived from SDR1 (HTAB {(args.sdr1 & 0xFFFF0000):#010x} - 0x2000)"
    return None, None

def dump(kdp, label):
    htab = kdp + 0x2000
    print(f"\n=== KDP base {kdp:#010x}  ({label}) ===")
    print(f"    HTAB top = KDP + 0x2000 = {htab:#010x}   (⚠ [KDP-8] is {kdp-8:#010x}, NOT HTAB-8 {htab-8:#010x})")
    for off, name, note in KDP_CELLS:
        print(f"  {kdp+off:#010x}  {name:<42} {note}")
    cb_guess = kdp + 0x1000 + 0x100  # EDP = KDP+0x1000 (typical), CB = EDP+0x100 — illustrative
    print(f"  --- ContextBlock cells (relative to the [KDP+0x658] SysContextPtr value; example CB={cb_guess:#010x}) ---")
    for off, name, note in CB_CELLS:
        print(f"   CB+{off:#05x}  {name:<32} {note}")

def main():
    p = argparse.ArgumentParser(description="Canonical NanoKernel KDP/ECB cell map for a base.",
                                epilog="Convention: KDP = (SDR1 & ~0xffff) - 0x2000 = SPRG0. "
                                       "Docs: docs/dev/AGENT-CONTEXT.md, docs/newworld-boot/memory-map.md.")
    p.add_argument("--sdr1", type=lambda x: int(x, 0))
    p.add_argument("--sprg0", type=lambda x: int(x, 0))
    p.add_argument("--kdp", type=lambda x: int(x, 0))
    p.add_argument("--classify", type=lambda x: int(x, 0), metavar="ADDR",
                   help="classify an address by arena (forge vs live vs ROM…) — use on a dispatch-probe r6/CB ptr")
    args = p.parse_args()
    if args.classify is not None:
        a = args.classify
        print(f"{a:#010x}  →  {arena(a)}")
        if "FORGE" in arena(a):
            print("  ⚠ A dispatch/CB probe firing here is on the PARAVIRTUAL FORGE task, NOT blue's live CB —")
            print("    do NOT read it as 'blue's launch path'. The 4× '+0x11c fired' false-positive was all forge CBs.")
        return
    kdp, label = derive_kdp(args)
    print(__doc__.split("\n\n")[1])  # the "WHY THIS EXISTS" paragraph — self-documenting
    if kdp is not None:
        dump(kdp, label)
        if (kdp & 0xFFFF0000) != (FORGE_KDP & 0xFFFF0000):
            print(f"\n  (forge KDP for comparison: {FORGE_KDP:#010x}; forge ECB {FORGE_ECB:#010x} — the paravirtual seed)")
    else:
        print("No base given — showing both canonical bases (pass --sdr1/--sprg0/--kdp for one):")
        dump(0x1fdfe000, "live (typical SDR1 0x1fe0001f)")
        dump(FORGE_KDP,  "FORGE (cpu_emulation.h:43 KERNEL_DATA_BASE — paravirtual seed)")
    print("\n⚠ Always confirm which base is live in YOUR boot: forge config (NK_SUPERVISOR gate=0) populates")
    print("  the FORGE KDP; three-gate LLE (gate=1) schedules from the LIVE KDP. Read the wrong base -> wrong verdict.")

if __name__ == "__main__":
    main()
