#!/usr/bin/env python3
"""
ss-oracle-traj.py — OFFLINE query tool over a RECORD-ONCE oracle trajectory.

Operation NewSheep diagnostic tooling. Read-only. This is the QUERY-MANY half of
the record-once/query-many oracle: qemu-r24-plugin.so's NS_R24_STREAM writes the
WHOLE genuine-68k boot trajectory to a file in ONE boot; this tool answers all
later oracle questions from that single file with no re-boot.

STREAM FORMAT (from qemu-r24-plugin.c, NS_R24_STREAM):
    # ns-r24-trajectory v1  window=on[0xLO,0xHI]
    # columns: index ppc_block_pc r24_68k_pc repeat_count
    <index> <ppc_block_pc:hex> <r24_68k_pc:hex> <repeat_count>
r24_68k_pc is the QEMU-native 68k PC (mac99 ROM 0xffc0xxxx / RAM 0x00exxxxx form),
index is a monotonic transition ordinal = the ORDERING key across the whole boot.

TRUTH PROTOCOL (positive control). r24 is the VA-independent execution ground
truth (oracle-measurement-discipline rule 2), but an OFFLINE "not executed" answer
is only trustworthy if the CAPTURE is non-empty and reached the phase of interest.
Every command therefore checks a KNOWN-LIVE control PC (default 0xffc00300, the
Fork-A ROM StartBoot control that is known to execute) is present in the stream. If
the control is ABSENT, the file is a stall/partial capture and NEGATIVE answers are
reported as UNTRUSTWORTHY (capture-suspect), not as "absent".

COMMANDS
    first-in-range LO HI      first record whose r24 in [LO,HI]  (entry-PC style)
    runs PC                   did r24 ever == PC?  (+ first transition index)
    order PC_A PC_B           which 68k PC first executes earlier
    count-distinct-in LO HI   how many DISTINCT r24 values fall in [LO,HI]

All addresses are hex (0x optional). Options:
    --control PC   override the known-live positive-control PC (default 0xffc00300)
    --file PATH / positional PATH   the NS_R24_STREAM file

EXAMPLES
    ss-oracle-traj.py traj.txt runs 0xffc0002c        # -> not executed (Fork-A)
    ss-oracle-traj.py traj.txt runs 0xffc00300        # -> executes
    ss-oracle-traj.py traj.txt order 0xffc00300 0xffc014e0
    ss-oracle-traj.py traj.txt first-in-range 0x00e00000 0x00efffff
"""
import sys, argparse

def parse_addr(s):
    return int(s, 16)

def load(path):
    """Single streaming pass (the file can be multi-GB / 80M+ lines, so we never
    hold all records). Returns (nrec, first, header) where first maps
    r24 -> (first_index, block_pc). First-occurrence data answers every query."""
    first = {}
    header = ""
    nrec = 0
    with open(path) as f:
        for line in f:
            if not line.strip():
                continue
            if line[0] == "#":
                if not header and "ns-r24-trajectory" in line:
                    header = line.lstrip("# ").rstrip()
                continue
            parts = line.split()
            if len(parts) < 3:
                continue
            idx = int(parts[0])
            r24 = int(parts[2], 16)
            nrec += 1
            if r24 not in first:
                first[r24] = (idx, int(parts[1], 16))
    return nrec, first, header

def control_status(first, control):
    """(present, first_index). The capture is trustworthy for NEGATIVE claims
    only if the known-live control PC is present."""
    if control in first:
        return True, first[control][0]
    return False, None

def banner(nrec, first, header, control):
    present, cidx = control_status(first, control)
    print("# stream: %d records, %d distinct r24; %s" %
          (nrec, len(first), header or "(no header)"))
    if present:
        print("# positive-control 0x%08x PRESENT (first index %d) -> negative answers TRUSTWORTHY"
              % (control, cidx))
    else:
        print("# !!! positive-control 0x%08x ABSENT -> CAPTURE-SUSPECT (stall/partial); "
              "negative answers UNTRUSTWORTHY" % control)
    return present

def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("file")
    ap.add_argument("cmd", choices=["first-in-range", "runs", "order", "count-distinct-in"])
    ap.add_argument("args", nargs="*")
    ap.add_argument("--control", default="0xffc00300")
    a = ap.parse_args()

    control = parse_addr(a.control)
    nrec, first, header = load(a.file)
    trustworthy = banner(nrec, first, header, control)

    if a.cmd == "runs":
        pc = parse_addr(a.args[0])
        if pc in first:
            print("EXECUTES 0x%08x  first-index=%d" % (pc, first[pc][0]))
        else:
            tag = "NOT-EXECUTED" if trustworthy else "NOT-FOUND (capture-suspect)"
            print("%s 0x%08x" % (tag, pc))

    elif a.cmd == "first-in-range":
        lo, hi = parse_addr(a.args[0]), parse_addr(a.args[1])
        best = None  # (index, r24, block_pc)
        for r24, (idx, block_pc) in first.items():
            if lo <= r24 <= hi and (best is None or idx < best[0]):
                best = (idx, r24, block_pc)
        if best is not None:
            print("FIRST-IN-RANGE r24=0x%08x index=%d ppc_block=0x%08x"
                  % (best[1], best[0], best[2]))
        else:
            tag = "NONE-IN-RANGE" if trustworthy else "NONE-IN-RANGE (capture-suspect)"
            print("%s [0x%08x,0x%08x]" % (tag, lo, hi))

    elif a.cmd == "order":
        pa, pb = parse_addr(a.args[0]), parse_addr(a.args[1])
        ta, tb = first.get(pa), first.get(pb)
        if ta is None or tb is None:
            miss = "0x%08x" % (pa if ta is None else pb)
            tag = "did-not-execute" if trustworthy else "not-found (capture-suspect)"
            print("CANNOT-ORDER: %s %s" % (miss, tag))
        else:
            ia, ib = ta[0], tb[0]
            if ia < ib:
                print("0x%08x BEFORE 0x%08x  (indices %d < %d)" % (pa, pb, ia, ib))
            else:
                print("0x%08x BEFORE 0x%08x  (indices %d < %d)" % (pb, pa, ib, ia))

    elif a.cmd == "count-distinct-in":
        lo, hi = parse_addr(a.args[0]), parse_addr(a.args[1])
        distinct = sorted(r for r in first if lo <= r <= hi)
        print("DISTINCT-IN [0x%08x,0x%08x] = %d" % (lo, hi, len(distinct)))
        for r in distinct:
            print("  0x%08x  first-index=%d" % (r, first[r][0]))

if __name__ == "__main__":
    main()
