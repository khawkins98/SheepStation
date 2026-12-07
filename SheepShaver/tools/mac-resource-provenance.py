#!/usr/bin/env python3
"""mac-resource-provenance.py — answer "which file did this live guest code come from?"

The RE question this exists for: a memwatch/probe trace names a *writer* by its 68k PC, but a
guest address is not provenance. Provenance means matching the bytes that were executing against
the candidate files on the boot medium (System, an Enabler, System Resources, Finder, the ROM)
and naming the resource type/id they sit in. Used to identify `'gpch'` 16/669 (#974 caller lane)
and `'boot'` 3 (#974 BootDrive lane).

Inputs are MacBinary files — extract them off the medium with hfsutils, which preserves the
resource fork that a plain copy would drop:

    hmount /Users/Shared/macemu/macos904.toast
    hcd "System Folder" && hcopy -m System ./System.bin

Verbs
-----
  match   LIVE.bin BASE ADDR[,ADDR...] FILE...   32-byte window lookup; prints file offset,
                                                 fork, resource type/id, and the load delta.
  sweep   LIVE.bin BASE LO HI STEP FILE...       many windows; the file whose matches share ONE
                                                 delta is the one loaded verbatim (see below).
  extract FILE TYPE ID OUT                       write one resource's data to OUT.

Reading a sweep — the decisive discriminator
--------------------------------------------
Two files can both carry the same routine (a System file and an Enabler often do). The file that
actually supplied the *running* copy is the one whose windows all agree on a **single delta**;
a sibling copy scores hits spread across several deltas, because it is the same source compiled
into a differently laid-out resource. In #974: the Enabler's `'boot'` 3 scored 189/240 at one
delta, the System's 146/240 across three — the Enabler's copy was the one executing.

Caveats
-------
- Relocated/scattered blocks (a `'gpch'` loaded into a nonrelocatable System-zone block) will
  never show one delta; many small deltas at one resource id is still a valid identification.
- A CHRP `Mac OS ROM` file is compressed: "no match" against it is UNDETERMINED, not a refutation
  that the code is ROM code. Compare against a *decompressed* ROM dump (`NS_DUMP_ROM`) instead.
- Transient blocks are freed and reused, so capture the live bytes AT the event
  (`qemu-memwatch-plugin.c` `mem=`), not from a later monitor read.
"""
import sys
import struct
import collections


def macbin_layout(b):
    """-> (data_off, data_len, rsrc_off, rsrc_len) for a MacBinary file, else None."""
    if len(b) < 128 or b[0] != 0 or b[74] != 0 or not (1 <= b[1] <= 63):
        return None
    dlen = struct.unpack('>I', b[83:87])[0]
    rlen = struct.unpack('>I', b[87:91])[0]
    return 128, dlen, 128 + ((dlen + 127) // 128) * 128, rlen


def res_map(b, rstart, rlen):
    """Parse a resource fork -> [(type, id, abs_data_off, length)]."""
    out = []
    try:
        rf = b[rstart:rstart + rlen]
        doff, moff = struct.unpack('>II', rf[:8])
        tl = moff + struct.unpack('>H', rf[moff + 24:moff + 26])[0]
        for i in range(struct.unpack('>H', rf[tl:tl + 2])[0] + 1):
            e = tl + 2 + i * 8
            rtype = rf[e:e + 4].decode('mac-roman', 'replace')
            rl = tl + struct.unpack('>H', rf[e + 6:e + 8])[0]
            for j in range(struct.unpack('>H', rf[e + 4:e + 6])[0] + 1):
                r = rl + j * 12
                rid = struct.unpack('>h', rf[r:r + 2])[0]
                dpos = doff + (struct.unpack('>I', rf[r + 4:r + 8])[0] & 0xFFFFFF)
                out.append((rtype, rid, rstart + dpos + 4,
                            struct.unpack('>I', rf[dpos:dpos + 4])[0]))
    except Exception as exc:                      # a non-resource file is a normal input
        print(f'    (resource map parse failed: {exc})', file=sys.stderr)
    return out


def owner(rmap, off):
    for (rtype, rid, rabs, rsz) in rmap:
        if rabs <= off < rabs + rsz:
            return rtype, rid, rsz, off - rabs
    return None


def load(f):
    b = open(f, 'rb').read()
    lay = macbin_layout(b)
    return b, lay, (res_map(b, lay[2], lay[3]) if lay else [])


def cmd_match(argv):
    live = open(argv[0], 'rb').read()
    base = int(argv[1], 0)
    windows = [int(w, 0) for w in argv[2].split(',')]
    for f in argv[3:]:
        b, lay, rmap = load(f)
        print(f'== {f} ({len(b)} B)' + (f'  MacBinary d={lay[1]} r={lay[3]}' if lay else ''))
        for w in windows:
            needle = live[w - base:w - base + 32]
            if len(needle) < 32 or len(set(needle)) < 4:
                print(f'   0x{w:08x}: window empty/degenerate — skipped')
                continue
            hits, s = [], 0
            while len(hits) <= 6:
                k = b.find(needle, s)
                if k < 0:
                    break
                hits.append(k)
                s = k + 1
            if not hits:
                print(f'   0x{w:08x}: no match')
            for k in hits:
                where = 'raw'
                if lay:
                    if lay[0] <= k < lay[0] + lay[1]:
                        where = f'DATA+0x{k - lay[0]:x}'
                    elif lay[2] <= k < lay[2] + lay[3]:
                        where = f'RSRC+0x{k - lay[2]:x}'
                o = owner(rmap, k)
                tag = f"  <- '{o[0]}' id={o[1]} ({o[2]} B) +0x{o[3]:x}" if o else ''
                print(f'   0x{w:08x}: off 0x{k:x} [{where}] '
                      f'delta=0x{(w - k) & 0xFFFFFFFF:08x}{tag}')


def cmd_sweep(argv):
    live = open(argv[0], 'rb').read()
    base, lo, hi, step = (int(x, 0) for x in argv[1:5])
    for f in argv[5:]:
        b, lay, rmap = load(f)
        deltas, res_hits, n_win, n_hit = collections.Counter(), collections.Counter(), 0, 0
        for a in range(lo, hi, step):
            w = live[a - base:a - base + 32]
            if len(w) < 32 or len(set(w)) < 4:
                continue
            n_win += 1
            k = b.find(w)
            if k < 0 or b.find(w, k + 1) >= 0:      # skip ambiguous (repeated) windows
                continue
            n_hit += 1
            deltas[(a - k) & 0xFFFFFFFF] += 1
            o = owner(rmap, k)
            if o:
                res_hits[(o[0], o[1], o[2])] += 1
        print(f'== {f}: {n_hit}/{n_win} unique-window matches')
        for d, c in deltas.most_common(3):
            print(f'   delta 0x{d:08x} x{c}')
        for r, c in res_hits.most_common(4):
            print(f"   '{r[0]}' id={r[1]} ({r[2]} B) x{c}")


def cmd_extract(argv):
    f, rtype, rid, out = argv[0], argv[1], int(argv[2]), argv[3]
    b, lay, rmap = load(f)
    for (t, i, rabs, rsz) in rmap:
        if t == rtype and i == rid:
            open(out, 'wb').write(b[rabs:rabs + rsz])
            print(f"extracted '{rtype}' id={rid} {rsz} B -> {out}")
            return 0
    print('not found', file=sys.stderr)
    return 1


if __name__ == '__main__':
    if len(sys.argv) < 2 or sys.argv[1] not in ('match', 'sweep', 'extract'):
        print(__doc__)
        sys.exit(2)
    sys.exit({'match': cmd_match, 'sweep': cmd_sweep,
              'extract': cmd_extract}[sys.argv[1]](sys.argv[2:]) or 0)
