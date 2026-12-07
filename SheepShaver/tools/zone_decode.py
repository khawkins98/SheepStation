#!/usr/bin/env python3
"""zone_decode.py — self-validating Mac Memory Manager zone-header decoder.

A "tool that can't lie" for the recurring SysZone/ApplZone reads in the NewSheep
heap walls (#80/#82). It decodes a classic Mac zone header, labels the fields, and
FLAGS pathologies (self-linked free-list, degenerate extent, free-list cycle) so a
degenerate zone can't be mis-read as healthy. Shared by HEAVY (parses an
`NS_M18_PAGED_READ` boot.log) and QEMU (`qemu-mon.py --zone`, which feeds raw words).

Zone header layout (classic Mac OS `Zone`, offsets from the zone pointer):
  +0x00  bkLim     limit pointer (end of zone)
  +0x04  purgePtr
  +0x08  hFstFree  first free master pointer block
  +0x0c  zcbFree   bytes free (LONG)
  +0x10  gzProc    grow-zone proc
  +0x14  moreMast / flags
  +0x1a  cntRel / heap fields
  +0x20  free-list head (the link the 0x50036256 free-walk follows: a4=[a4+0x20])

Usage:
  # decode a HEAVY boot.log's atexit zone read (paged-read dumped the header):
  zone_decode.py --log boot.log --zone 0x10000000
  # decode raw words (e.g. from qemu-mon.py / hand): base then >=9 hex words
  zone_decode.py --base 0x10000000 0x100017f0 0 0 0xb0 0 0 0 0 0x10000000
  # positive control: pass --posctl VALUE (e.g. the [0x100] reset word) to assert read-path validity
"""
import argparse, re, sys

# field offset (in 4-byte words) -> (name, is_pointer)
FIELDS = [
    (0x00, "bkLim",   True),
    (0x04, "purgePtr", True),
    (0x08, "hFstFree", True),
    (0x0c, "zcbFree",  False),
    (0x10, "gzProc",   True),
    (0x20, "freeHead", True),  # the [zone+0x20] link the free-walk follows
]
DEGENERATE_THRESHOLD = 0x10000  # < 64 KB zone = degenerate for a system heap
CYCLE_WALK_STEPS = 16


def words_from_log(path, base):
    """Extract consecutive 32-bit words starting at `base` from an NS_M18_PAGED_READ log.
    Returns {ea: value} and the last positive-control value seen ([0x100]-style)."""
    cells, posctl = {}, None
    # lines look like:  [0xADDR] -> pa=0x... val=0xVVVVVVVV  MEASURED(...)
    pat = re.compile(r"\[0x([0-9a-fA-F]+)\][^\n]*val=0x([0-9a-fA-F]+)")
    for line in open(path, errors="replace"):
        m = pat.search(line)
        if not m:
            continue
        ea, val = int(m.group(1), 16), int(m.group(2), 16)
        cells[ea] = val
        if ea == 0x100:
            posctl = val
    return cells, posctl


def decode(base, word_at, posctl=None):
    """word_at: callable ea->value (or None if unreadable). Returns (lines, flags, ok)."""
    out, flags = [], []
    # positive control first — never report a zone over a dead read path
    read_ok = True
    if posctl is not None:
        ok = (posctl == 0x48000008)  # PPC reset vector 'b +8'
        out.append(f"  POSCTL [0x100]=0x{posctl:08x} {'OK' if ok else 'FAIL'} (read path {'valid' if ok else 'DEAD'})")
        read_ok = ok
    bk = word_at(base + 0x00)
    fields = {}
    for off, name, is_ptr in FIELDS:
        v = word_at(base + off)
        fields[name] = v
        out.append(f"  +0x{off:02x} {name:<9} = " + ("(unread)" if v is None else f"0x{v:08x}"))
    if bk is not None:
        size = (bk - base) & 0xffffffff
        out.append(f"  size(bkLim-zone) = 0x{size:08x} ({size//1024} KB)")
        if size < DEGENERATE_THRESHOLD:
            flags.append(f"DEGENERATE_EXTENT(size=0x{size:x} < 0x{DEGENERATE_THRESHOLD:x})")
    fh = fields.get("freeHead")
    if fh is not None:
        if fh == base:
            flags.append("SELF_LINK([zone+0x20]==zone)")
        # walk the free-list, detect cycle / non-termination
        seen, a4, chain = set(), fh, []
        for _ in range(CYCLE_WALK_STEPS):
            if a4 == 0:
                break
            chain.append(a4)
            if a4 in seen:
                flags.append(f"FREELIST_CYCLE(revisits 0x{a4:08x} after {len(chain)} steps)")
                break
            seen.add(a4)
            nxt = word_at(a4 + 0x20)
            if nxt is None:
                out.append(f"  freelist walk: 0x{a4:08x} -> (next unread); stop")
                break
            a4 = nxt
        else:
            flags.append(f"FREELIST_NONTERM(no NIL in {CYCLE_WALK_STEPS} steps)")
        if chain:
            out.append("  freelist: " + " -> ".join(f"0x{x:08x}" for x in chain[:8]) + (" ..." if len(chain) > 8 else ""))
    return out, flags, read_ok


def main():
    ap = argparse.ArgumentParser(description="Decode + validate a Mac MemMgr zone header.")
    ap.add_argument("--log", help="NS_M18_PAGED_READ boot.log to parse")
    ap.add_argument("--base", help="zone base (hex), e.g. 0x10000000")
    ap.add_argument("--zone", help="alias for --base")
    ap.add_argument("--posctl", help="positive-control value (hex) for the read path; default reads [0x100] from --log")
    ap.add_argument("words", nargs="*", help="raw header words (hex) when not using --log: w0 w1 ... (>=9)")
    a = ap.parse_args()
    base = int((a.base or a.zone or "0"), 16)
    if not base:
        ap.error("need --base/--zone (hex)")

    posctl = int(a.posctl, 16) if a.posctl else None
    if a.log:
        cells, log_posctl = words_from_log(a.log, base)
        if posctl is None:
            posctl = log_posctl
        word_at = lambda ea: cells.get(ea)
    elif a.words:
        ws = [int(w, 16) for w in a.words]
        word_at = lambda ea, _b=base, _w=ws: (_w[(ea - _b) // 4] if 0 <= (ea - _b) // 4 < len(_w) else None)
    else:
        ap.error("provide --log or raw words")

    print(f"[ZONE 0x{base:08x}]")
    lines, flags, read_ok = decode(base, word_at, posctl)
    for l in lines:
        print(l)
    if not read_ok:
        print("  VERDICT: UNRELIABLE (positive control failed — do not trust these values)")
        return 2
    if flags:
        print("  FLAGS: " + "  ".join(flags))
        print("  VERDICT: MALFORMED ZONE")
        return 1
    print("  FLAGS: none")
    print("  VERDICT: zone looks well-formed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
