#!/usr/bin/env python3
# ss-hnfo-diff.py -- NKHWInfo ('Hnfo') field-diff (environment-fidelity, of-audit family).
#
# WHAT: the NK COPIES the NKHWInfo/'Hnfo' record verbatim from boot-arg r9 into KDP.HWInfo
#   (elliotnunn/NanoKernel Init.s:148-167) -- it computes NONE of it, so every under-populated
#   field is OUR producer's bug. HEAVY carries TWO copies: the LIVE Hnfo (0x1fdf4f00, built by
#   the NK template-copy at SS 0x503106a4) and the FORGE Hnfo (0x68ff4f00, hand-built in glue).
#   This tool parses an NS_M18_PAGED_READ dump of each, maps every word to the PPCInfoRecordsPriv.s
#   field contract, and flags NIL / suspicious fields + which consumer reads each.
#
# WHY: sibling of ss-arena-audit.py -- the arena audit finds pointers that land in unmapped
#   memory; THIS finds Hnfo fields that are NIL/wrong where a real producer would fill them
#   (e.g. VectorMaskTable +0x14 NIL starves EXT delivery). Names the gaps in the ~27-field
#   record we populate ~3 of. Contract: agent-memory nkhwinfo_hnfo_contract +
#   docs/archive/2026-07/planning/newsheep/reference-study/producer-contract/NKHWINFO-CONTRACT.md. Issue #101/#215.
#
# INPUT: an NS_M18_PAGED_READ dump log containing `[0x<base>....] -> ... val=0x........ MEASURED`
#   lines for one or both Hnfo bases. Offline by default (committed sample); pass --log <boot.log>.
#
# CAVEAT: the field map is from the RE'd oracle record (kHWInfoVer=0x0102, Size~0xA0). A live
#   NKHWInfoVer > 0x0102 can extend past +0xa0 (the +0xa8 SKEW field seen live) -- fields beyond
#   the contract are reported as UNMAPPED-TAIL, not asserted. Consumer attributions are CITED
#   from the DeviceTreeBase-reader enumeration (copypass-decider) / the contract, not guessed.

import sys, os, re, argparse

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
SAMPLE = os.path.join(HERE, "oracle-corpus", "arena-backing-901", "hnfo-dump-901.sample.txt")

LIVE_BASE  = 0x1fdf4f00
FORGE_BASE = 0x68ff4f00

# ---- the NKHWInfo field contract (offset -> (name, expect, consumer)) ----------------
# expect: 'ptr'  (should be a non-NIL, backed pointer)
#         'scalar'(a small constant/enum; NIL may be wrong)
#         'tag'  (the 'Hnfo' magic)
#         'dyn'  (runtime/NK-managed; NIL at boot is fine)
CONTRACT = {
    0x00: ("UniversalInfoTableBase?/parcel-copy base", "ptr",
           "machine-detect; live=0x00c00000 ROM-copy band"),
    0x04: ("DeviceTreeBase", "ptr",
           "NR importer 0x500444ba (move.l 0x4(a4)); the ONLY +0x04 reader (copypass-decider)"),
    0x08: ("DeviceTreeEnd/UniversalInfoTableBase", "ptr",
           "DT extent end (live=DTBase+0x363d8) / oracle UniversalInfoTableBase -- semantic conflict"),
    0x0c: ("(DT/section length)", "scalar", "live=0x00003000"),
    0x10: ("VectorLookupTable (short* by source#)", "ptr",
           "NK EXT dispatch (ExternalInts.s); nkhwinfo contract +0x10"),
    0x14: ("VectorMaskTable (long* by level)", "ptr",
           "NK EXT mask -- NIL here STARVES EXT delivery (the load-bearing NIL)"),
    0x18: ("OpenPICBaseAddr", "ptr",
           "NK PPC EXT reads it (ExternalInts.s:856); MMIO aperture (0xf3040000)"),
    0x28: ("PendingInts (64-bit)", "dyn", "runtime interrupt state; NK-managed"),
    0x70: ("'Hnfo' tag", "tag", "record magic 0x486e666f"),
    0x74: ("machine-id/version word", "scalar", "live=0x00403035"),
    0x76: ("machine-id", "scalar", "machine-detect consumer"),
    0x78: ("SCC-A vector", "scalar", "SCC serial interrupt vector"),
    0x7a: ("SCC-B vector", "scalar", "SCC serial interrupt vector"),
    0x80: ("VIAIntVect (=0x19 Cuda 60Hz)", "scalar",
           "Cuda 60Hz tick source vector -- contract says 0x19"),
    0x8c: ("CompletedInts", "dyn", "NK-managed interrupt bookkeeping"),
}
# offsets that are pointers we EXPECT backed+non-NIL for a faithful producer
PTR_OFFS = {off for off, (n, e, c) in CONTRACT.items() if e == "ptr"}

def parse_dump(path, base):
    """Return {offset:int -> value:int} for cells [base .. base+0xc0) found in the dump."""
    fields = {}
    if not os.path.exists(path):
        return fields
    rx = re.compile(r"\[0x([0-9a-fA-F]{8})\]\s*->.*val=0x([0-9a-fA-F]+)\s+MEASURED")
    for line in open(path, errors="replace"):
        m = rx.search(line)
        if not m:
            continue
        ea = int(m.group(1), 16); val = int(m.group(2), 16)
        if base <= ea < base + 0xc0:
            fields[ea - base] = val
    return fields

def annotate(base, fields, label):
    print("\n" + "-" * 92)
    print("%s Hnfo @ 0x%08x  (%d cells captured)" % (label, base, len(fields)))
    print("-" * 92)
    print("%-6s %-10s %-40s %-8s %s" % ("off", "value", "field", "verdict", "consumer/note"))
    nil_ptrs = []
    for off in sorted(fields):
        val = fields[off]
        meta = CONTRACT.get(off)
        if meta is None:
            # only show non-zero unmapped cells to reduce noise
            if val != 0:
                print("%-6s 0x%08x %-40s %-8s %s"
                      % ("+0x%02x" % off, val, "(unmapped)", "info", "not in contract"))
            continue
        name, expect, consumer = meta
        verdict = "ok"
        if expect == "ptr":
            if val == 0:
                verdict = "NIL-PTR"; nil_ptrs.append((off, name, consumer))
            else:
                verdict = "ptr-set"
        elif expect == "tag":
            verdict = "ok" if val == 0x486e666f else "BAD-TAG"
        elif expect == "scalar":
            verdict = "zero?" if val == 0 else "set"
        print("%-6s 0x%08x %-40s %-8s %s"
              % ("+0x%02x" % off, val, name[:40], verdict, consumer[:40]))
    return nil_ptrs

def main():
    ap = argparse.ArgumentParser(description="NKHWInfo 'Hnfo' field-diff (live vs forge)")
    ap.add_argument("--log", default=SAMPLE, help="NS_M18_PAGED_READ dump (boot.log or sample)")
    args = ap.parse_args()

    print("=" * 92)
    print("NKHWInfo 'Hnfo' FIELD-DIFF  (harness: ss-hnfo-diff.py, issues #101/#215)")
    print("=" * 92)
    print("source: %s" % args.log)
    print("contract: PPCInfoRecordsPriv.s kHWInfoVer=0x0102 Size~0xA0 (elliotnunn NanoKernel RE).")
    print("NK copies r9 verbatim -> every NIL-PTR here is OUR producer's under-population.")

    live  = parse_dump(args.log, LIVE_BASE)
    forge = parse_dump(args.log, FORGE_BASE)
    nil_live  = annotate(LIVE_BASE, live, "LIVE (NK template-copy, SS 0x503106a4)") if live else []
    nil_forge = annotate(FORGE_BASE, forge, "FORGE (glue hand-built)") if forge else []

    # ---- live-vs-forge divergence ----
    if live and forge:
        print("\n" + "-" * 92)
        print("LIVE vs FORGE divergence (contract pointer/tag/scalar fields that differ)")
        print("-" * 92)
        for off in sorted(set(live) | set(forge)):
            if off not in CONTRACT:
                continue
            lv, fv = live.get(off), forge.get(off)
            if lv != fv:
                name = CONTRACT[off][0]
                print("  +0x%02x %-38s live=0x%08x forge=0x%08x"
                      % (off, name[:38], lv or 0, fv or 0))

    # ---- gap summary ----
    print("\n" + "=" * 92)
    print("GAP SUMMARY -- NIL pointer fields (a faithful producer fills these):")
    for tag, nils in (("LIVE", nil_live), ("FORGE", nil_forge)):
        if nils:
            print("  %s: %s" % (tag, ", ".join("+0x%02x %s" % (o, n) for o, n, _ in nils)))
        else:
            print("  %s: (all contract pointers non-NIL, or struct not captured)" % tag)
    print("=" * 92)
    return 0

if __name__ == "__main__":
    sys.exit(main())
