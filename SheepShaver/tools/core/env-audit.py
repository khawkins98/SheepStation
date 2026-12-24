#!/usr/bin/env python3
# env-audit.py — unified ENVIRONMENT-DEMAND report (issue #216 Part B2).
#
# WHY: HEAVY runs the REAL Mac OS ROM, so a boot wall is almost always OUR
# environment being incomplete — a missing NameRegistry node, a stubbed OF-CI
# call, a wrong boot-arg — not the ROM's logic. The ROM's OWN queries are
# therefore the SPEC for the environment we must provide. This tool folds the
# per-surface demand fragments into ONE report, each row:
#
#     ROM asked X  (surface)  ->  HEAVY answered Z  ->  reference (QEMU) answers W
#
# so the missing environment is named, in one place, from the ROM's demands.
#
# SURFACES (row sources):
#   NameRegistry  — the $abe9 demand-audit (NS_M18_NR_DEMAND). NEW in #216 and the
#                   high-value piece: it is exactly the surface that cost the #201
#                   arc (the ROM asks RegistryEntryByPath for device-tree props
#                   HEAVY never authored). Offline-replayable from a boot capture.
#   OF-CI         — getprop/finddevice/canon (make of-audit "completeness"). DONE
#                   elsewhere; folded here when a capture is supplied (--of).
#   Hnfo          — ConfigInfo/NKSystemInfo field reads (ss-hnfo-diff). Partial.
#   arena         — arena backing (ss-arena-audit). DONE elsewhere.
#
# This tool is OFFLINE and replayable: it parses committed/boot captures, never
# boots. The committed sample lives in tools/oracle-corpus/nr-demand-901.sample.log.
#
# Usage:
#   env-audit.py [--nr CAPTURE] [--of CAPTURE] [--json]
#   (defaults to the committed NR-demand sample so `make env-audit` runs offline.)

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
DEFAULT_NR = os.path.join(HERE, "oracle-corpus", "nr-demand-901.sample.log")

# QEMU/real-Apple reference: on a real NewWorld boot the OF device-tree IS
# populated, so these device-tree property lookups RESOLVE. This is the "reference
# answers W" column — what a working environment provides. Keep this list grounded
# in the demand capture; it is a documentation aid, not an oracle read.
DEVTREE_REFERENCE_PRESENT = True   # real Apple OF publishes Devices:device-tree:*

NR_LINE = re.compile(
    r"\[NR-DEMAND\]\s+\$abe9\s+d0=(0x[0-9a-fA-F]+)\s+@(0x[0-9a-fA-F]+)\s+"
    r'lookup\s+"([^"]*)"(?:\s+/\s+([^\s].*?))?\s+->\s+(.*)$'
)
NR_SUMMARY = re.compile(r"\[NR-DEMAND\]\s+summary:\s+(.*)$")


def parse_nr(path):
    """Parse an NS_M18_NR_DEMAND capture into demand rows + summary."""
    rows, summary = [], None
    if not path or not os.path.exists(path):
        return rows, summary
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            line = line.rstrip("\n")
            m = NR_SUMMARY.search(line)
            if m:
                summary = m.group(1)
                continue
            m = NR_LINE.search(line)
            if not m:
                continue
            sel, pc, s0, s1, answer = m.groups()
            notfound = "NOT-FOUND" in answer
            rows.append({
                "surface": "NameRegistry",
                "selector": sel,
                "pc": pc,
                "path": s0,
                "extra": s1 or "",
                "heavy": answer,
                "notfound": notfound,
            })
    return rows, summary


def reference_for(row):
    """The 'reference (QEMU) answers W' column for a demand row."""
    p = row["path"]
    if "device-tree" in p or "device-tree" in row["extra"]:
        return "PRESENT (real Apple OF publishes device-tree)" \
            if DEVTREE_REFERENCE_PRESENT else "unknown"
    if row["selector"] in ("0x0", "0x7"):   # search/iterate mechanics
        return "mechanism (dispatch present)"
    return "unknown"


def dedup(rows):
    """Collapse identical (path, notfound) demands so the report is a demand SET.
    Different call-sites for the same path/verdict are one environment demand."""
    seen, out = set(), []
    for r in rows:
        key = (r["surface"], r["path"], r["notfound"])
        if key in seen:
            continue
        seen.add(key)
        out.append(r)
    return out


def main():
    ap = argparse.ArgumentParser(description="Unified environment-demand report (#216).")
    ap.add_argument("--nr", default=DEFAULT_NR,
                    help="NS_M18_NR_DEMAND capture (default: committed sample).")
    ap.add_argument("--of", default=None, help="OF-CI demand capture (optional).")
    ap.add_argument("--json", action="store_true", help="Emit JSON instead of a table.")
    args = ap.parse_args()

    nr_rows, nr_summary = parse_nr(args.nr)
    nr_rows = dedup(nr_rows)

    if args.json:
        import json
        print(json.dumps({
            "nr_summary": nr_summary,
            "rows": [dict(r, reference=reference_for(r)) for r in nr_rows],
        }, indent=2))
        return 0

    print("=" * 100)
    print("ENVIRONMENT-DEMAND REPORT (#216)  —  what the ROM asked vs what HEAVY provided")
    print("  ROM asked X (surface)  ->  HEAVY answered Z  ->  reference (QEMU) answers W")
    print("=" * 100)
    if not nr_rows:
        print("  (no NameRegistry demand rows — supply --nr CAPTURE or regenerate the sample)")
    else:
        print(f"\n[surface: NameRegistry]  source: {args.nr}")
        for r in nr_rows:
            flag = "NOT-FOUND" if r["notfound"] else "ok"
            path = r["path"] if r["path"] != "(no string arg)" else "(selector-only call)"
            print(f"  {flag:>9}  d0={r['selector']:<5} \"{path}\"")
            print(f"             HEAVY: {r['heavy']}")
            print(f"             ref:   {reference_for(r)}")
        if nr_summary:
            print(f"\n  NR summary: {nr_summary}")

    missing = [r for r in nr_rows if r["notfound"]]
    print("\n" + "-" * 100)
    print(f"MISSING ENVIRONMENT: {len(missing)} distinct demand(s) HEAVY could not satisfy "
          f"(of {len(nr_rows)} unique).")
    for r in missing:
        print(f"    - [{r['surface']}] {r['path']}")
    print("-" * 100)
    print("These NOT-FOUND rows ARE the environment spec: providing them is what advances the boot.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
