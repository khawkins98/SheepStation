#!/usr/bin/env python3
"""
ss-bootstate-diff.py — the #201-class detector's comparator.

Diffs a HEAVY boot-state capture (emitted by NS_M18_BOOTSTATE, module
SheepShaver/src/machine/ns_bootstate.cpp) against the QEMU reference corpus
(SheepShaver/tools/oracle-corpus/heap-diff-901.json) and reports the EARLIEST boot
MILESTONE at which a MEASURED (non-OF-confounded) guest-state cell diverges.

WHY (the marathon this prevents): #201 was a faithful dormant ROM bug whose ROOT was an
EARLY guest-STATE divergence (a frozen ~86 KB System zone, because HEAVY never issues the
populated CFM connect) that only MATURED into a park ~6M trace records later. We chased the
symptom (the park PC) for a marathon instead of the source (the early zone divergence). This
tool re-derives that early divergence AUTOMATICALLY from a single capture — it would have
flagged #201 at the dr68k-start milestone, not at the park.

TRUTH PROTOCOL (the reason this tool is careful, not loud):
  * The QEMU reference boots via OpenBIOS, which PRE-LOADS the System; HEAVY boots via the
    Trampoline and never mounts. So several cells are OF-INFIDEL between the two boots —
    notably zone EXTENT and absolute PLACEMENT. Reporting those as bugs would cry wolf.
  * Each cell therefore carries a CONFOUND class. The tool compares placement-INVARIANT,
    STRUCTURAL properties (is the free-list head NIL vs self-linked? is gzProc installed?)
    as MEASURED (actionable), and reports extent/placement differences as SHAPE (advisory).
  * A MEASURED divergence is a real, HEAVY-specific malformation. A SHAPE divergence is a
    boot-path artifact you must still eyeball (the #201 extent gap lives here — annotated).

INPUTS
  --heavy PATH     HEAVY capture: either the JSON written by NS_M18_BOOTSTATE=/path/x.json,
                   or a slot-boot boot.log (the [BOOTSTATE-JSON BEGIN]..END block is sliced
                   out automatically).
  --reference PATH QEMU reference corpus (default: oracle-corpus/heap-diff-901.json next to
                   this script).
  --json           machine-readable verdict to stdout.
  --gate           exit non-zero if ANY MEASURED divergence is present (a make-able gate).

USAGE
  # after a HEAVY slot boot with NS_M18_BOOTSTATE=1 (see docs/newworld-boot playbook):
  python3 ss-bootstate-diff.py --heavy <rundir>/boot.log
  # or from a dedicated JSON sink:
  python3 ss-bootstate-diff.py --heavy /tmp/heavy-bootstate.json --json
"""
import argparse, json, os, re, sys

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
DEFAULT_REF = os.path.join(HERE, "oracle-corpus", "heap-diff-901.json")

# Milestone ordering (earliest first). The tool reports the FIRST in this order that has a
# MEASURED divergence. HEAVY milestone id -> the QEMU reference landmark it is fairly
# comparable to (both PRE-MOUNT under Rule 0; HEAVY never mounts so it has no post-mount
# milestone to compare against the QEMU steady state).
MILESTONE_ORDER = ["dr68k-start", "zone-built", "terminal-park"]
HEAVY_TO_QEMU_LANDMARK = {
    "dr68k-start":   "premount-cfm-connect",
    "zone-built":    "premount-cfm-connect",
    "terminal-park": "premount-cfm-connect",
}

def zone_base_valid(base):
    """A zone-header comparison is only meaningful once the System zone is BUILT. Before
    InitZone runs, SysZone(*(0x2a6)) is 0 and every header read is garbage (0xffffffff) —
    comparing that against the QEMU pre-mount reference is a FALSE positive. MEASURED
    2026-07-11: HEAVY's dr68k-start milestone has SysZone==0 (zone built later, in 68k
    StartInit). Treat such a milestone as UNCOMPARABLE, not divergent."""
    return base is not None and 0x1000 <= base < 0x40000000

def hexv(s):
    if s is None: return None
    if isinstance(s, int): return s
    try: return int(str(s), 16) if str(s).lower().startswith("0x") else int(str(s))
    except Exception: return None

def classify_freehead(val, base):
    """Structural class of a zone free-list head, placement-invariant."""
    if val is None:            return "unknown"
    if val == 0:               return "NIL"          # healthy empty list
    if base is not None and val == base: return "SELF-LINK"  # malformed (the #201 signature)
    if 0x1000 <= val < 0x40000000: return "VALID-PTR"
    return "GARBAGE"

def extent_bucket(base, bkLim):
    if base is None or bkLim is None or bkLim == 0xffffffff: return None
    n = bkLim - base
    if n < 0: return None
    return n

# ---- HEAVY capture loading ---------------------------------------------------------------

def load_heavy(path):
    txt = open(path, "r", errors="replace").read()
    # If it's a raw JSON capture, parse directly.
    s = txt.lstrip()
    if s.startswith("{"):
        return json.loads(txt)
    # Otherwise slice the framed block out of a boot.log.
    m = re.search(r"\[BOOTSTATE-JSON BEGIN\][^\n]*\n(\{.*?\n\})\n\[BOOTSTATE-JSON END\]",
                  txt, re.DOTALL)
    if not m:
        sys.exit("ss-bootstate-diff: no [BOOTSTATE-JSON BEGIN] block and not raw JSON in %s\n"
                 "  (did the boot run with NS_M18_BOOTSTATE=1 and reach the drain?)" % path)
    return json.loads(m.group(1))

def heavy_milestone(cap, mid):
    for m in cap.get("milestones", []):
        if m.get("id") == mid:
            return m
    return None

# ---- QEMU reference loading --------------------------------------------------------------

def qemu_landmark(ref, name):
    for lm in ref.get("landmarks", []):
        if lm.get("id") == name:
            return lm
    return None

# ---- the cell comparators ----------------------------------------------------------------
# Each returns (status, detail): status in AGREE / MEASURED / SHAPE.

def compare_milestone(h, q):
    """Compare one HEAVY milestone snapshot h against one QEMU landmark q."""
    rows = []
    h_low = h.get("lowmem", {})
    h_hdr = h.get("syszone_header", {})
    h_base = hexv(h.get("syszone_ptr"))

    q_hdr = q.get("syszone_header", {})
    q_low = q.get("lowmem", {})
    q_base = hexv(q.get("syszone_ptr_0x2a6"))

    # --- MEASURED: free-list head structural class (the #201 first_divergence cell) ---
    h_fh = hexv(h_hdr.get("free_head_+0x20"))
    q_fh = hexv(q_hdr.get("free_head_+0x20"))
    hc, qc = classify_freehead(h_fh, h_base), classify_freehead(q_fh, q_base)
    rows.append(("free_head(+0x20) class",
                 "MEASURED" if hc != qc else "AGREE",
                 "HEAVY=%s(%s) QEMU=%s(%s)" % (hc, hexs(h_fh), qc, hexs(q_fh))))

    # --- MEASURED: gzProc installed? (both pre-mount => usually both 0; a divergence is real) ---
    h_gz = hexv(h_hdr.get("gzProc_+0x10"))
    q_gz = hexv(q_hdr.get("gzProc_+0x10"))
    h_gzi, q_gzi = (h_gz not in (0, None, 0xffffffff)), (q_gz not in (0, None, 0xffffffff))
    rows.append(("gzProc installed?",
                 "MEASURED" if h_gzi != q_gzi else "AGREE",
                 "HEAVY=%s QEMU=%s" % (h_gzi, q_gzi)))

    # --- SHAPE (advisory, OF-confounded): zone extent. THE #201 SOURCE lives here. ---
    h_ext = extent_bucket(h_base, hexv(h_hdr.get("bkLim_+0x00")))
    q_ext = extent_bucket(q_base, hexv(q_hdr.get("bkLim_+0x00")))
    ext_div = (h_ext is not None and q_ext is not None and
               # >2x apart counts as a shape divergence worth surfacing
               (max(h_ext, q_ext) > 2 * max(1, min(h_ext, q_ext))))
    rows.append(("zone extent (bkLim-base) [OF-confounded]",
                 "SHAPE" if ext_div else "AGREE",
                 "HEAVY=%s QEMU=%s%s" % (kb(h_ext), kb(q_ext),
                    "  <-- #201: HEAVY zone never grows (un-issued CFM connect)" if ext_div else "")))

    # --- SHAPE: absolute placement of the zone base (RAMBase differs by design) ---
    place_div = (h_base is not None and q_base is not None and h_base != q_base)
    rows.append(("syszone base placement",
                 "SHAPE" if place_div else "AGREE",
                 "HEAVY=%s QEMU=%s (both = bottom of usable RAM)" % (hexs(h_base), hexs(q_base))))

    # --- SHAPE: ApplZone==SysZone (pre-mount both collapse; real only post-InitApplZone) ---
    h_appl = hexv(h_low.get("ApplZone_0x2aa"))
    q_appl = hexv(q_low.get("ApplZone_0x2aa"))
    # skip when ApplZone is not yet mapped/set at this instant (0xffffffff/None) — an
    # un-set ApplZone is a timing artifact of the capture instant, not a divergence.
    if h_appl not in (None, 0xffffffff) and q_appl is not None:
        h_split = (h_base is not None and h_appl != h_base)
        q_split = (q_base is not None and q_appl != q_base)
        rows.append(("ApplZone split from SysZone?",
                     "SHAPE" if h_split != q_split else "AGREE",
                     "HEAVY=%s QEMU=%s" % (h_split, q_split)))

    return rows

def hexs(v): return "0x%08x" % v if isinstance(v, int) else str(v)
def kb(n):   return "%.1fKB" % (n / 1024.0) if isinstance(n, int) else "n/a"

# ---- main --------------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description="boot-state differential: earliest HEAVY-vs-QEMU divergence")
    ap.add_argument("--heavy", required=True, help="HEAVY capture JSON or slot-boot boot.log")
    ap.add_argument("--reference", default=DEFAULT_REF, help="QEMU reference corpus JSON")
    ap.add_argument("--json", action="store_true", help="machine-readable verdict")
    ap.add_argument("--gate", action="store_true", help="exit non-zero on any MEASURED divergence")
    args = ap.parse_args()

    cap = load_heavy(args.heavy)
    ref = json.load(open(args.reference))

    result = {"milestones": [], "first_measured_divergence": None,
              "reference": os.path.basename(args.reference)}
    earliest = None

    for mid in MILESTONE_ORDER:
        h = heavy_milestone(cap, mid)
        if h is None:
            result["milestones"].append({"id": mid, "status": "NOT-CAPTURED"})
            continue
        qname = HEAVY_TO_QEMU_LANDMARK.get(mid)
        q = qemu_landmark(ref, qname)
        if q is None:
            result["milestones"].append({"id": mid, "status": "NO-REFERENCE", "ref_landmark": qname})
            continue
        if not zone_base_valid(hexv(h.get("syszone_ptr"))):
            result["milestones"].append({"id": mid, "status": "UNCOMPARABLE (zone not built: SysZone=%s)"
                                          % (h.get("syszone_ptr")), "ref_landmark": qname})
            continue
        rows = compare_milestone(h, q)
        measured = [r for r in rows if r[1] == "MEASURED"]
        shape    = [r for r in rows if r[1] == "SHAPE"]
        m_entry = {"id": mid, "ref_landmark": qname,
                   "measured_divergences": [{"cell": r[0], "detail": r[2]} for r in measured],
                   "shape_divergences":    [{"cell": r[0], "detail": r[2]} for r in shape],
                   "rows": [{"cell": r[0], "status": r[1], "detail": r[2]} for r in rows]}
        result["milestones"].append(m_entry)
        if measured and earliest is None:
            earliest = {"id": mid, "ref_landmark": qname,
                        "cells": [r[0] for r in measured]}

    result["first_measured_divergence"] = earliest

    if args.json:
        print(json.dumps(result, indent=2))
    else:
        print("=== boot-state differential (HEAVY vs %s) ===" % result["reference"])
        for m in result["milestones"]:
            st = m.get("status", "")
            if st.startswith("NOT-CAPTURED") or st.startswith("NO-REFERENCE") or st.startswith("UNCOMPARABLE"):
                print("\n[%s] %s" % (m["id"], st)); continue
            print("\n[%s]  (vs QEMU %s)" % (m["id"], m["ref_landmark"]))
            for r in m["rows"]:
                mark = {"AGREE": "  ok ", "MEASURED": " ** ", "SHAPE": "  ~  "}[r["status"]]
                print("  %s %-9s %-40s %s" % (mark, r["status"], r["cell"], r["detail"]))
        print("\n--- VERDICT ---")
        if earliest:
            print("EARLIEST MEASURED divergence: milestone '%s' (vs QEMU %s)" %
                  (earliest["id"], earliest["ref_landmark"]))
            print("  malformed cells: %s" % ", ".join(earliest["cells"]))
            print("  -> this is the SOURCE to chase; do NOT chase the downstream park.")
        else:
            # No malformed cell. Surface the earliest SHAPE (OF-confounded) divergence — it
            # can still be the load-bearing SOURCE (the #201 extent gap lives here), it just
            # needs human classification (is it a real starvation, or a boot-path artifact?).
            shape_here = None
            for m in result["milestones"]:
                if m.get("shape_divergences"):
                    shape_here = m; break
            print("No MEASURED (malformed-cell) divergence found.")
            if shape_here:
                print("Earliest SHAPE (OF-confounded, advisory) divergence: milestone '%s':" % shape_here["id"])
                for sd in shape_here["shape_divergences"]:
                    print("  ~ %-42s %s" % (sd["cell"], sd["detail"]))
                print("  -> SHAPE != benign. Classify it (starvation vs boot-path artifact) with")
                print("     the playbook: docs/newworld-boot/BOOTSTATE-DIVERGENCE-PLAYBOOK.md.")
            else:
                print("  (and no SHAPE divergence either — HEAVY matches the reference at every milestone.)")

    if args.gate and earliest:
        sys.exit(2)

if __name__ == "__main__":
    main()
