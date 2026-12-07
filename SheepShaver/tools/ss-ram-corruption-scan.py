#!/usr/bin/env python3
"""ss-ram-corruption-scan.py -- zero-boot lazy-switch corruption signatures in a guest RAM dump.

WHY THIS EXISTS
---------------
#2051 (vector) and #2053 (FP) showed that guest data is silently overwritten when the NanoKernel's
lazy VR/FPR switch runs inside ROM BlockMove, and #2056 asked whether that damage reaches Memory
Manager structures. All three were answered from retained exit RAM with throwaway session scripts.
This tool is those scripts made durable: one read-only CLI over a raw guest RAM dump
(`ram-at-exit.bin`, optionally `.gz`; file offset == guest physical address), no emulator.

SUBCOMMANDS
-----------
  splat   Runs of 16-byte-aligned rows where >= --min-lanes of the 16 lanes hold one byte X
          (a vector-register splat image), each fitted to an intact copy source in the same dump.
          The #2051 BlockMove shape is `{X x14, Y, Z}`; #2044's ppat colour-table variants are
          `{X, Y, X x14}` and `{P, Q, X x12, R, 0}`. The session scanner only matched the first
          (lanes 0-13 equal) and so missed #2044; the default here is the dominant-lane rule, and
          `--shape 2051` reproduces the old filter for comparison.
  fp8     16-byte units `{x, 0, D}` where D is an integer-valued double shaped like a TimeBase
          value (high word 0x41e00000..0x420fffff, D <= a Ticks-derived TB bound), isolated (no
          neighbouring unit holds one). Each hit is classified by its owning SysZone block. STACK
          hits (a compiled FP routine's own frame, #2053 comment "FP+8 hits by owning heap block")
          are LEGIT and excluded by default; `--include-legit` shows them.
  heap    Strict SysZone chain walk (`next.prev == this`), relHandle -> master-pointer checks,
          dangling master pointers, free-list consistency, and where fp8/splat/TB@+8 units land
          (header, master-pointer block, body). `--stacks` adds the PPC back-chain frame census.
  lanefit Per-lane source offsets for a known damaged region against a known intact source
          (same dump or `--src-dump`), i.e. the lane function of #2051/#2044.
  extent  First/last byte where a victim differs from a region on which all control dumps
          agree, with both ends' alignment mod 16 (the #2051 "16-byte alignment test").

WHAT A HIT DOES AND DOES NOT ESTABLISH
--------------------------------------
* Exit RAM only. A header that was damaged, used, and rewritten before exit is invisible (#2056).
* A splat run that FITs a source is a vector-register image of that source (VERIFIED shape); it
  does not name the writer. A run whose source is gone is UNFIT, so splat counts are a FLOOR
  (P4-A1's 4 rows in #2051 are such a case).
* fp8 is a self-contained shape filter with no control diff; a unique legitimate TB field that is
  not in a stack block still counts. HANDLE-HEAD hits in otherwise-zero 0x20/0x30 handles are of
  UNKNOWN type (#2053). NESTED-HANDLE-HEAD is a duplicate image of a main-heap block, not a
  separate event.
* The VM on/off label is inferred from `$B78` (a heap pointer means VM-on). That agreed with the
  profile for 107 of 112 dumps in #2053; treat it as SUSPECTED, never as the arm of record.
* The TB bound assumes --tb-hz (default 25 MHz) and a slack factor; a dump whose Ticks is wrong
  gets a wrong bound.

EXIT: 0 scanned; 1 only with --fail-on-hit and at least one non-legit hit; 2 UNMEASURED (numpy
missing, unreadable dump, or no plausible SysZone for a subcommand that needs one).

Requires numpy (vectorised scans over a 256 MiB dump). Read-only: never writes the dump.
"""

import argparse
import bisect
import collections
import gzip
import json
import mmap
import struct
import sys

try:
    import numpy as np
except ImportError:  # reported as UNMEASURED by main(), never as a clean scan
    np = None

# Low-memory globals (Inside Macintosh). All big-endian.
LM_TICKS = 0x16A      # Ticks (long)
LM_SYSZONE = 0x2A6    # SysZone (ptr)
LM_DSERR = 0xAF0      # DSErrCode (word) -- records transitions; 0000/ffff are not errors
LM_B78 = 0xB78        # VM-on heap pointer; 0 or ffffffff on VM-off (heuristic, see docstring)

# Zone geometry measured on retained 9.2.x dumps (#2056 walker): the first block header sits at
# zone+0x30, the free-list head pointer at zone+0x54 and its anchor at zone+0x48, and a free
# block's +12 word is the next free block. Free tags have top byte 0x00/0x10; nonrel 0x6b; rel 0xab.
ZONE_FIRST_BLOCK = 0x30
ZONE_FREE_HEAD = 0x54
ZONE_FREE_ANCHOR = 0x48
FREE_TAGS = (0x00, 0x10)
VALID_TAGS = (0x00, 0x10, 0x6B, 0xAB, 0x2B, 0xEB, 0x4B, 0x8B, 0x1B, 0x3B)
REL_TAG = 0xAB
MP_BLOCK_TAG16 = 0x6B11   # nonrel blocks carrying master pointers (observed in every dump)
# The two chain breaks present in every VM-on dump (#2056): the zone trailer, and the 0x100120
# block whose tail the VM page list overwrites (the known VM-shadow seam, not new damage).
SEAM_TAG, SEAM_SIZE = 0x6B000004, 0x00100120

TB_HI_MIN, TB_HI_MAX = 0x41E00000, 0x420FFFFF
FILE_MGR_STACK = b"File_Mgr_Stack"

# #2051's BlockMove vperm image relative to the splat anchor S (source byte of lanes 0-13):
# lane 14 = src[S+17], lane 15 = src[S+12].
LANE_FUNCTION_2051 = {14: 17, 15: 12}


class Unmeasured(Exception):
    """Input cannot be measured; main() prints UNMEASURED and exits 2."""


# --------------------------------------------------------------------------- dump access

class Dump:
    def __init__(self, path):
        self.path = path
        try:
            with open(path, "rb") as f:
                magic = f.read(2)
            if path.endswith(".gz") or magic == b"\x1f\x8b":
                with gzip.open(path, "rb") as g:
                    self.buf = g.read()
            else:
                f = open(path, "rb")
                self.buf = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
                f.close()
        except (OSError, ValueError, EOFError) as ex:
            raise Unmeasured(f"cannot read dump {path}: {ex}")
        if len(self.buf) < 0x1000:
            raise Unmeasured(f"dump {path} is {len(self.buf)} bytes, too small for low memory")
        self.arr = np.frombuffer(self.buf, dtype=np.uint8)
        self.size = len(self.buf)

    def be32(self, off):
        if off < 0 or off + 4 > self.size:
            return None
        return struct.unpack(">I", self.buf[off:off + 4])[0]

    def be16(self, off):
        return struct.unpack(">H", self.buf[off:off + 2])[0]

    def meta(self):
        b78 = self.be32(LM_B78)
        if b78 in (0, 0xFFFFFFFF):
            vm = "off"
        elif 0 < b78 < min(self.size, 0x10000000):
            vm = "on"
        else:
            vm = "unknown"
        return dict(path=self.path, size=self.size, syszone=self.be32(LM_SYSZONE),
                    ticks=self.be32(LM_TICKS), dserr="%04x" % self.be16(LM_DSERR),
                    b78="%08x" % b78, vm_guess=vm)

    def tb_bound(self, tb_hz, slack):
        return max(self.be32(LM_TICKS) or 0, 1) / 60.0 * tb_hz * slack

    def hexrow(self, a):
        return self.buf[a:a + 16].hex()


def is_tb_double(hi, lo, tb_ub):
    if not (TB_HI_MIN <= hi <= TB_HI_MAX):
        return False
    v = struct.unpack(">d", struct.pack(">II", hi, lo))[0]
    return v == int(v) and v <= tb_ub


# --------------------------------------------------------------------------- heap walker

class Heap:
    """Strict SysZone chain walk. Header = {prev, tag, size, x}; a step is valid when the tag's top
    byte is a known kind, size >= 16 and % 16 == 0, the block ends inside the zone, prev equals the
    previous header, and the next header's prev points back here (or the block ends at the limit).
    On failure a BREAK is recorded and the walk resyncs to the next 16-aligned address that passes
    the same test without the prev check. Resync can accept a forged header; a break is the
    reliable signal, the block list after a break is best-effort."""

    def __init__(self, dump):
        self.d = dump
        w = dump.be32
        z = w(LM_SYSZONE)
        if not z or z % 4 or z + 0x60 > dump.size:
            raise Unmeasured("SysZone [$2A6]=%s is not a plausible zone pointer" % (
                "unreadable" if z is None else "%08x" % z))
        lim = w(z)
        if lim is None or not (z + 0x60 < lim <= dump.size):
            raise Unmeasured("SysZone %08x bkLim %s is outside the dump" % (
                z, "unreadable" if lim is None else "%08x" % lim))
        self.Z, self.LIM = z, lim
        self.blocks, self.breaks = [], []
        cur, prevh = z + ZONE_FIRST_BLOCK, None
        while cur < lim:
            ok, why = self._check(cur, prevh)
            if ok:
                self.blocks.append((cur, w(cur + 4), w(cur + 8), w(cur + 12)))
                prevh = cur
                cur += w(cur + 8)
                continue
            start = cur
            cur += 16
            while cur < lim and not self._check(cur, None)[0]:
                cur += 16
            hdr = [w(start + i) for i in (0, 4, 8, 12)] if start + 16 <= dump.size else None
            self.breaks.append(dict(at=start, to=cur, why=why, prevblk=prevh, hdr=hdr))
            prevh = None
        self.starts = [b[0] for b in self.blocks]
        self.by_start = {b[0]: b for b in self.blocks}

    def _check(self, h, prevh):
        w = self.d.be32
        if h % 16 or h < self.Z or h + 16 > self.LIM:
            return False, "range"
        pv, tg, sz = w(h), w(h + 4), w(h + 8)
        if tg >> 24 not in VALID_TAGS:
            return False, "tag %08x" % tg
        if sz < 16 or sz % 16 or h + sz > self.LIM:
            return False, "size %08x" % sz
        if prevh is not None and pv != prevh:
            return False, "prev %08x!=%08x" % (pv, prevh)
        if h + sz < self.LIM and w(h + sz) != h:
            return False, "next.prev %08x (next@%08x)" % (w(h + sz), h + sz)
        return True, ""

    def owner(self, a):
        i = bisect.bisect_right(self.starts, a) - 1
        if i >= 0 and self.blocks[i][0] <= a < self.blocks[i][0] + self.blocks[i][2]:
            return self.blocks[i]
        return None

    def contains(self, a):
        return self.Z <= a < self.LIM

    def is_baseline_break(self, brk):
        hd = brk["hdr"]
        return brk["at"] == self.LIM - 16 or bool(hd and hd[1] == SEAM_TAG and hd[2] == SEAM_SIZE)

    def mp_blocks(self):
        w = self.d.be32
        mp = set()
        for (a, tg, sz, x) in self.blocks:
            if tg >> 24 == REL_TAG:
                o = self.owner(self.Z + x)
                if o:
                    mp.add(o[0])
            if tg >> 16 == MP_BLOCK_TAG16:
                mp.add(a)
        return mp

    def integrity(self):
        """Master-pointer, dangling-MP and free-list checks. Each list is capped; counts are not."""
        w = self.d.be32
        Z, LIM = self.Z, self.LIM
        relstarts = {}
        mpbad = []
        for (a, tg, sz, x) in self.blocks:
            if tg >> 24 == REL_TAG:
                relstarts[a + 16] = a
                mp = Z + x
                got = w(mp) if mp + 4 <= self.d.size else None
                if not (Z <= mp < LIM) or got != a + 16:
                    mpbad.append(dict(block="%08x" % a, mp="%08x" % mp,
                                      holds="%08x" % got if got is not None else None))
        mpblocks = self.mp_blocks()
        dangling = []
        for m in sorted(mpblocks):
            a, tg, sz, x = self.by_start[m]
            for q in range(a + 16, a + sz, 4):
                v = w(q)
                if not v or not (Z <= v < LIM) or v in relstarts:
                    continue
                o = self.owner(v)
                if o and o[0] in mpblocks:   # free master pointers chain through MP blocks
                    continue
                dangling.append(dict(mp="%08x" % q, value="%08x" % v,
                                     owner=("%08x:%08x" % (o[0], o[1])) if o else None))
        free = {b[0] for b in self.blocks if (b[1] >> 24) in FREE_TAGS}
        seen, chain = set(), []
        f = w(Z + ZONE_FREE_HEAD)
        while f is not None and Z <= f < LIM and f != Z + ZONE_FREE_ANCHOR and f not in seen \
                and len(chain) < 1_000_000:
            seen.add(f)
            chain.append(f)
            f = w(f + 12)
        return dict(
            master_pointer_mismatch=len(mpbad), master_pointer_mismatch_list=mpbad[:50],
            mp_blocks=len(mpblocks),
            dangling_master_pointers=len(dangling), dangling_list=dangling[:50],
            free_blocks=len(free), free_list_length=len(chain),
            free_list_not_free=["%08x" % x for x in chain if x not in free][:50],
            free_not_on_list=["%08x" % x for x in sorted(free - seen)][:50])

    def backchain_frames(self, a, blk):
        """PPC back-chain evidence near a: 8-aligned words within +-2 KiB that point up into the
        same block by <= 8 KiB and whose target also chains up (#2053 STACK rule)."""
        w = self.d.be32
        b0, _, size, _ = blk
        end = b0 + size
        lo = max(b0 + 16, a - 0x800) & ~7
        hi = min(end - 4, a + 0x800)
        n = 0
        for q in range(lo, hi, 8):
            v = w(q)
            if q < v <= q + 0x2000 and v % 8 == 0 and v < end - 8:
                v2 = w(v)
                if v < v2 <= v + 0x2000 and v2 % 8 == 0 and v2 <= end:
                    n += 1
        return n


# --------------------------------------------------------------------------- fp8

def fp8_candidates(dump, tb_ub, lo, hi):
    """Isolated {x, 0, D} units in [lo, hi). Returns list of (addr, x, D)."""
    lo = (lo + 15) & ~15
    hi = hi & ~15
    if hi <= lo:
        return []
    seg = dump.arr[lo:hi]
    wv = seg.view(">u4").reshape(-1, 4)
    dd = seg.view(">f8").reshape(-1, 2)[:, 1]
    with np.errstate(invalid="ignore"):
        tbok = (wv[:, 2] >= TB_HI_MIN) & (wv[:, 2] <= TB_HI_MAX) & (dd == np.floor(dd)) & (dd <= tb_ub)
    rec = tbok & (wv[:, 1] == 0)
    nb = np.zeros_like(tbok)
    nb[1:] |= tbok[:-1]
    nb[:-1] |= tbok[1:]
    iso = np.flatnonzero(rec & ~nb)
    return [(lo + int(i) * 16, int(wv[i, 0]), int(dd[i])) for i in iso]


def fp8_filtered_reason(x, D):
    """#2053 per-unit filters: constants that are multiples of 1024, and units whose x word looks
    like the high word of a double (then the unit is an array of doubles, not {x, 0, D})."""
    if D % 1024 == 0:
        return "D%1024==0"
    if 0x3F0 <= (x >> 20) <= 0x43F or (x >> 20) == 0x7FF:
        return "x-is-double-like"
    return None


def fp8_classify(heap, a):
    d = heap.d
    w = d.be32
    o = heap.owner(a)
    if not o:
        return "NOBLOCK", {}
    b0, tag, size, rh = o
    info = dict(block="%08x" % b0, tag="%08x" % tag, size=size, off=a - b0, relhandle="%08x" % rh)
    if (tag >> 24) in FREE_TAGS:
        return "FREE", info
    if d.buf[b0 + 16:b0 + 16 + len(FILE_MGR_STACK)] == FILE_MGR_STACK:
        return "STACK", info
    nf = heap.backchain_frames(a, o)
    info["frames"] = nf
    if nf >= 3:
        return "STACK", info
    pv, tg, sz = w(a - 16), w(a - 12), w(a - 8)
    if ((tg >> 24) & 0x3F) == 0x2B and sz >= 0x20 and sz % 16 == 0 and pv < a - 16 \
            and a - 16 - pv <= 0x10000:
        info.update(inner_tag="%08x" % tg, inner_size=sz)
        return ("HANDLE-HEAD" if a - b0 == 16 else "NESTED-HANDLE-HEAD"), info
    if b0 + size - a == 16:
        return "BLOCK-TAIL", info
    return "IN-DATA", info


LEGIT_FP8 = {"STACK"}


def scan_fp8(dump, args):
    tb_ub = dump.tb_bound(args.tb_hz, args.tb_slack)
    heap = Heap(dump)
    lo, hi = (0, dump.size) if args.all_ram else (heap.Z, heap.LIM)
    hits, excluded, filtered = [], collections.Counter(), collections.Counter()
    for (a, x, D) in fp8_candidates(dump, tb_ub, lo, hi):
        why = None if args.no_filter else fp8_filtered_reason(x, D)
        if why:
            filtered[why] += 1
            continue
        if heap.contains(a):
            cls, info = fp8_classify(heap, a)
        else:
            cls, info = "OUTSIDE-ZONE", {}
        if cls in LEGIT_FP8 and not args.include_legit:
            excluded[cls] += 1
            continue
        info.update(addr="%08x" % a, x="%08x" % x, D=D, cls=cls, legit=cls in LEGIT_FP8,
                    unit=dump.hexrow(a))
        hits.append(info)
    return dict(tb_bound=tb_ub, scope="all-ram" if args.all_ram else "syszone",
                hits=hits, excluded_legit=dict(excluded), filtered=dict(filtered),
                classes=dict(collections.Counter(h["cls"] for h in hits)))


def apply_recurrence(results, n):
    """Across >= n dumps, a D value or address present in >= n dumps is a constant or a legit
    fixed slot (#2053 dropped 0fdff610/0f71e110 this way), not an event."""
    vals, addrs = collections.defaultdict(set), collections.defaultdict(set)
    for i, r in enumerate(results):
        for h in r["hits"]:
            vals[h["D"]].add(i)
            addrs[h["addr"]].add(i)
    dropped = 0
    for r in results:
        keep = []
        for h in r["hits"]:
            if len(vals[h["D"]]) >= n or len(addrs[h["addr"]]) >= n:
                dropped += 1
                r["filtered"]["recurs-in>=%d-dumps" % n] = r["filtered"].get(
                    "recurs-in>=%d-dumps" % n, 0) + 1
            else:
                keep.append(h)
        r["hits"] = keep
        r["classes"] = dict(collections.Counter(h["cls"] for h in keep))
    return dropped


# --------------------------------------------------------------------------- splat

def dominant_rows(arr, min_lanes, lo=0, hi=None, chunk=1 << 20):
    """Per 16-byte row in [lo, hi): (row_index_array, dominant byte, count). Pigeonhole: if >=
    min_lanes lanes hold X then at most 16-min_lanes do not, so X is in one of the first
    17-min_lanes lanes; testing those lanes as candidates finds every qualifying row."""
    hi = len(arr) if hi is None else hi
    lo = (lo + 15) & ~15
    n = (hi - lo) // 16
    rows = arr[lo:lo + n * 16].reshape(-1, 16)
    out_i, out_b, out_c = [], [], []
    probes = max(1, 17 - min_lanes)
    for s in range(0, n, chunk):
        r = rows[s:s + chunk]
        best_c = np.zeros(len(r), dtype=np.int16)
        best_b = np.zeros(len(r), dtype=np.uint8)
        for c in range(probes):
            cnt = (r == r[:, c:c + 1]).sum(axis=1, dtype=np.int16)
            upd = cnt > best_c
            best_c[upd] = cnt[upd]
            best_b[upd] = r[upd, c]
        sel = np.flatnonzero((best_c >= min_lanes) & (best_c < 16))
        out_i.append(sel + s + lo // 16)
        out_b.append(best_b[sel])
        out_c.append(best_c[sel])
    if not out_i:
        return (np.zeros(0, dtype=np.int64),) * 3
    return np.concatenate(out_i), np.concatenate(out_b), np.concatenate(out_c)


def shape_2051(row, x):
    return all(b == x for b in row[:14]) and (row[14] != x or row[15] != x)


def find_runs(dump, args, lo, hi):
    idx, byt, _ = dominant_rows(dump.arr, args.min_lanes, lo, hi)
    runs = []
    k, n = 0, len(idx)
    while k < n:
        j = k
        while j + 1 < n and idx[j + 1] == idx[j] + 1:
            j += 1
        rows = [int(q) for q in idx[k:j + 1]]
        xs = [int(b) for b in byt[k:j + 1]]
        k = j + 1
        if args.shape == "2051":
            # Legacy #2053 filter: keep only the maximal sub-runs whose rows are {X x14, Y, Z}.
            sub, subx = [], []
            for r, x in list(zip(rows, xs)) + [(None, None)]:
                if r is not None and shape_2051(dump.buf[r * 16:r * 16 + 16], x):
                    sub.append(r)
                    subx.append(x)
                    continue
                if len(sub) >= args.min_rows and len(set(subx)) >= args.min_distinct:
                    runs.append((sub[0] * 16, subx))
                sub, subx = [], []
            continue
        if len(rows) >= args.min_rows and len(set(xs)) >= args.min_distinct:
            runs.append((rows[0] * 16, xs))
    return runs


def _row_dominance(bs):
    return collections.Counter(bs).most_common(1)[0][1]


def _lane_matches(arr, bases, rows, i, n):
    """Boolean per base: some j in [0, 32) has rows[k, i] == arr[base + 16k + j] for every k."""
    ok = np.zeros(len(bases), dtype=bool)
    for j in range(32):
        live = np.flatnonzero(~ok)
        for k in range(n):
            if len(live) == 0:
                break
            live = live[arr[bases[live] + 16 * k + j] == rows[k, i]]
        ok[live] = True
    return ok


def _source_dominance(arr, Q, n):
    """Mean, over the 2n aligned source quads, of the most common byte's lane count. A vperm image
    loses information, so its true source quads are NOT themselves splat-like; bitmaps, fills and
    duplicated structures are, and they fit by coincidence (measured on Soff1)."""
    tot = 0
    for k in range(n):
        for h in (0, 16):
            q = arr[Q + 16 * k + h:Q + 16 * k + h + 16]
            tot += int(np.bincount(q, minlength=256).max())
    return tot / (2.0 * n)


def fit_run(dump, D, xs, args, counts):
    """Fit a splat run to a vperm image of an intact source in the same dump.

    Model (#2051): each damaged unit k is vperm(vA_k, vB_k, G) where vA_k/vB_k are the two
    16-ALIGNED source quads an lvx pair loads (lvx ignores the low four address bits) and G is one
    fixed permute control. So for one 16-aligned base Q, every lane i reads arr[Q + 16k + g_i]
    with a fixed g_i in [0, 32). The splat lanes share one g_s; candidates are the positions S
    with arr[S + 16k] == X_k for every k, and Q is S - S%16 or S - S%16 - 16.

    The 32-byte aligned window is the discriminator: an unconstrained +-offset search fits
    repetitive bitmaps and duplicated structures by coincidence (measured on Soff1: 65 "fits",
    almost all bitmap/fill data). Evidence is scored in bits (sum of -log2 byte frequency over the
    matched bytes, minus the cost of choosing S, Q and each lane's g_i); FIT needs --min-bits.
    Byte independence is an approximation: structured data can still exceed the threshold, so a
    FIT is a candidate vector image, VERIFIED only after reading the bytes."""
    arr, n = dump.arr, len(xs)
    rows = arr[D:D + 16 * n].reshape(n, 16)
    splat = [i for i in range(16) if all(int(rows[k, i]) == xs[k] for k in range(n))]
    free = [i for i in range(16) if i not in splat]
    const = [i for i in free if len(set(int(v) for v in rows[:, i])) == 1]
    kstar = min(range(n), key=lambda k: counts[xs[k]])
    if counts[xs[kstar]] > args.max_candidates:
        return dict(status="AMBIGUOUS", reason="anchor byte %02x occurs %d times" % (
            xs[kstar], counts[xs[kstar]]), splat_lanes=splat)
    cand = np.flatnonzero(arr == xs[kstar]).astype(np.int64) - 16 * kstar
    cand = cand[(cand >= 32) & (cand + 16 * n + 32 <= len(arr))]
    for k in range(n):
        if len(cand) == 0:
            break
        cand = cand[arr[cand + 16 * k] == xs[k]]
    # A source overlapping the damaged run is the run itself, not a source.
    cand = cand[(cand + 16 * n + 32 < D) | (cand - 32 >= D + 16 * n)]
    if len(cand) == 0:
        return dict(status="UNFIT", reason="no stride-16 source for the splat bytes", splat_lanes=splat)
    if len(cand) > args.max_sources:
        return dict(status="AMBIGUOUS", reason="%d candidate sources" % len(cand), splat_lanes=splat)
    best = None
    for back in (0, 16):
        bases = cand - (cand % 16) - back
        score = np.zeros(len(cand), dtype=np.int32)
        for i in free:
            score += _lane_matches(arr, bases, rows, i, n)
        top = np.flatnonzero(score == score.max())[:1000]
        # Among equally good sources prefer one consistent with the #2051 lane function, then the
        # most informative one (least splat-like quads).
        for j in top:
            dom = _source_dominance(arr, int(bases[j]), n)
            c = int(cand[j])
            f2051 = all(i in splat for i in range(14)) and all(
                int(arr[c + 16 * k + off]) == int(rows[k, i])
                for i, off in LANE_FUNCTION_2051.items() for k in range(n))
            key = (int(score[j]), f2051, -dom)
            if best is None or key > best[0]:
                best = (key, int(cand[j]), int(bases[j]), dom)
    _, S, Q, src_dom = best
    total = float(len(arr))
    logp = lambda b: -np.log2(max(counts[b], 1) / total)
    lanes, bits = {}, sum(logp(x) for x in xs) - np.log2(total) - 1.0
    for i in range(16):
        if i in splat:
            lanes[i] = [S - Q]
            continue
        m = [j for j in range(32) if all(int(arr[Q + 16 * k + j]) == int(rows[k, i]) for k in range(n))]
        if m and i not in const:
            lanes[i] = m
            bits += sum(logp(int(rows[k, i])) for k in range(n)) - np.log2(32)
        elif m or i in const:
            # A constant lane (e.g. always 00) explains nothing by itself, but keep every
            # matching g so the #2051 lane-function check below can still see its offset.
            lanes[i] = m if m else "const=%02x" % int(rows[0, i])
        else:
            lanes[i] = None
    explained = sum(1 for v in lanes.values() if v is not None)
    by_offset = sum(1 for i in free if i not in const and isinstance(lanes[i], list))
    if explained < 16:
        status = "PARTIAL"
    elif src_dom >= args.max_source_dominance:
        status = "REPETITIVE"
    elif (by_offset or not free) and bits >= args.min_bits:
        status = "FIT"
    else:
        status = "WEAK"
    # #2051 lane function: lanes 0-13 = src[S], lane 14 = src[S+17], lane 15 = src[S+12].
    is2051 = all(i in splat for i in range(14)) and all(
        isinstance(lanes.get(i), list) and (S - Q + off) in lanes[i]
        for i, off in LANE_FUNCTION_2051.items())
    # Lane signature relative to the splat byte: stale permute controls are deterministic (#2044),
    # so one signature recurring across runs or dumps is stronger evidence than any single fit.
    gs = S - Q
    sig = ["s" + ",".join(str(i) for i in splat)]
    for i in free:
        v = lanes[i]
        sig.append("%d:%s" % (i, ("%+d" % (v[0] - gs)) if isinstance(v, list) and len(v) == 1
                              else ("*" if isinstance(v, list) else (v or "?"))))
    return dict(status=status, src="%08x" % S, quad_base="%08x" % Q, evidence_bits=round(float(bits), 1),
                signature="|".join(sig),
                source_dominance=round(src_dom, 2),
                splat_lanes=splat, candidates=int(len(cand)),
                lanes={str(i): v for i, v in lanes.items()}, lane_function_2051=is2051)


def scan_splat(dump, args):
    lo, hi = 0, dump.size
    if args.zone:
        heap = Heap(dump)
        lo, hi = heap.Z, heap.LIM
    runs = find_runs(dump, args, lo, hi)
    counts = np.bincount(dump.arr, minlength=256) if not args.no_fit else None
    out = []
    for n_run, (D, xs) in enumerate(runs):
        rec = dict(addr="%08x" % D, rows=len(xs), distinct_x=len(set(xs)),
                   first_row=dump.hexrow(D))
        if args.no_fit:
            rec["fit"] = dict(status="NOT-FITTED")
        elif n_run >= args.fit_limit:
            rec["fit"] = dict(status="NOT-FITTED", reason="beyond --fit-limit")
        else:
            rec["fit"] = fit_run(dump, D, xs, args, counts)
        out.append(rec)
    st = collections.Counter(r["fit"]["status"] for r in out)
    fits = [r for r in out if r["fit"]["status"] == "FIT"]
    return dict(scope="syszone" if args.zone else "all-ram", shape=args.shape,
                min_lanes=args.min_lanes, min_rows=args.min_rows, runs=out, status_counts=dict(st),
                fitted_rows=sum(r["rows"] for r in fits),
                fitted_rows_2051=sum(r["rows"] for r in fits if r["fit"]["lane_function_2051"]),
                fit_signatures=dict(collections.Counter(r["fit"]["signature"] for r in fits)))


# --------------------------------------------------------------------------- heap subcommand

def stack_census(heap):
    """#2051/#2053 heapstacks census: frame = 8-aligned a with back chain [a]=b, a<b<=a+0x2000,
    chain length >= 4 and >= 2 saved LRs ([b+8]) in ROM 0x50000000-0x503fffff, the 0x3e/0x3f
    fragment arenas or the 0x68 emulator arena. Grouped by owning block."""
    d = heap.d
    lo, hi = heap.Z >> 2, heap.LIM >> 2
    seg = d.arr[lo * 4:hi * 4].view(">u4").astype(np.int64)
    addr = np.arange(lo, hi, dtype=np.int64) * 4
    cand = np.flatnonzero((addr % 8 == 0) & (seg > addr) & (seg - addr <= 0x2000) & (seg % 8 == 0)
                          & (seg < heap.LIM))
    w = d.be32

    def code(x):
        return 0x50000000 <= x < 0x50400000 or (x >> 24) in (0x3E, 0x3F, 0x68)

    per = collections.Counter()
    for i in cand:
        cur = int(addr[i])
        n, nlr = 1, 0
        for _ in range(6):
            x = w(cur)
            if x is None or not (x > cur and x - cur <= 0x2000 and x % 8 == 0 and x + 12 < d.size):
                break
            if code(w(x + 8)):
                nlr += 1
            n += 1
            cur = x
        if n >= 4 and nlr >= 2:
            o = heap.owner(int(addr[i]))
            per["%08x" % o[0] if o else "gap"] += 1
    return [dict(block=k, frames=v, tag="%08x" % heap.by_start[int(k, 16)][1] if k != "gap" else None)
            for k, v in per.most_common() if v >= 3]


def scan_heap(dump, args):
    heap = Heap(dump)
    tb_ub = dump.tb_bound(args.tb_hz, args.tb_slack)
    starts = set(heap.starts)
    brk_at = {b["at"] for b in heap.breaks}
    mpblocks = heap.mp_blocks()

    def where(a):
        if a in starts:
            return "HDR-VALID"
        if a in brk_at:
            return "HDR-BREAK"
        o = heap.owner(a)
        if not o:
            return "NOBLOCK"
        if o[0] in mpblocks:
            return "MPBLOCK"
        if (o[1] >> 24) in FREE_TAGS:
            return "FREEBODY"
        return "BODY"

    placements = collections.Counter()
    notable = []

    def place(kind, a):
        wh = where(a)
        placements["%s/%s" % (kind, wh)] += 1
        if wh != "BODY" and len(notable) < 300:
            notable.append(dict(kind=kind, addr="%08x" % a, where=wh, unit=dump.hexrow(a)))

    for (a, x, D) in fp8_candidates(dump, tb_ub, heap.Z, heap.LIM):
        place("FP8", a)
    seg = dump.arr[heap.Z:heap.Z + ((heap.LIM - heap.Z) // 16) * 16]
    wv = seg.view(">u4").reshape(-1, 4)
    dd = seg.view(">f8").reshape(-1, 2)[:, 1]
    with np.errstate(invalid="ignore"):
        tb8 = np.flatnonzero((wv[:, 2] >= TB_HI_MIN) & (wv[:, 2] <= TB_HI_MAX)
                             & (dd == np.floor(dd)) & (dd <= tb_ub))
    for i in tb8:
        place("TB@+8", heap.Z + int(i) * 16)
    sargs = argparse.Namespace(min_lanes=args.min_lanes, min_rows=3, min_distinct=2, shape="dominant")
    for (D, xs) in find_runs(dump, sargs, heap.Z, heap.LIM):
        for k in range(len(xs)):
            place("SPLAT", D + 16 * k)
    breaks = []
    for b in heap.breaks:
        hd, sig = b["hdr"], []
        if hd and is_tb_double(hd[2], hd[3], tb_ub):
            sig.append("TB@+8")
        if hd and is_tb_double(hd[0], hd[1], tb_ub):
            sig.append("TB@+0")
        if _row_dominance(dump.buf[b["at"]:b["at"] + 16]) >= args.min_lanes:
            sig.append("SPLAT")
        breaks.append(dict(at="%08x" % b["at"], resync="%08x" % b["to"], why=b["why"],
                           prev=("%08x" % b["prevblk"]) if b["prevblk"] else None,
                           hdr=dump.hexrow(b["at"]), signatures=sig,
                           baseline=heap.is_baseline_break(b)))
    res = dict(zone="%08x" % heap.Z, limit="%08x" % heap.LIM, blocks=len(heap.blocks),
               breaks=breaks, nonbaseline_breaks=sum(1 for b in breaks if not b["baseline"]),
               placements=dict(placements), notable_placements=notable)
    res.update(heap.integrity())
    if args.stacks:
        res["stacks"] = stack_census(heap)
    return res


# --------------------------------------------------------------------------- lanefit / extent

def lanefit(dump, src_dump, dst, length, src, window):
    n = length // 16
    rows = dump.arr[dst:dst + 16 * n].reshape(n, 16)
    s = src_dump.arr
    if src - window < 0 or src + 16 * n + 16 + window > len(s):
        raise Unmeasured("source window %08x+-%d runs off the source dump" % (src, window))
    win = np.stack([s[src + 16 * k - window:src + 16 * k + 16 + window] for k in range(n)])
    lanes = {}
    for i in range(16):
        m = np.flatnonzero((win == rows[:, i:i + 1]).all(axis=0)) - window
        lanes[str(i)] = [int(o) for o in m[:8]]
    return dict(dst="%08x" % dst, rows=n, src="%08x" % src, src_dump=src_dump.path, window=window,
                lanes=lanes, unexplained=[i for i, v in lanes.items() if not v])


def extent(victim, controls, start, length):
    a = victim.arr[start:start + length]
    cs = [c.arr[start:start + length] for c in controls]
    agree = np.ones(len(a), dtype=bool)
    for c in cs[1:]:
        agree &= (c == cs[0])
    diff = np.flatnonzero(agree & (a != cs[0]))
    vary = int((~agree).sum())
    if len(diff) == 0:
        return dict(ndiff=0, controls_vary=vary)
    first, last = start + int(diff[0]), start + int(diff[-1])
    return dict(ndiff=int(len(diff)), first="%08x" % first, last="%08x" % last,
                first_mod16=first % 16, end_mod16=(last + 1) % 16, span=last + 1 - first,
                controls_vary=vary)


# --------------------------------------------------------------------------- CLI

def _int(s):
    return int(s, 0) if s.lower().startswith("0x") else int(s, 16)


def _print_text(cmd, res):
    for r in res["dumps"]:
        m = r["meta"]
        print("RAMSCAN-DUMP: %s size=%d vm_guess=%s B78=%s DSErr=%s ticks=%s syszone=%s" % (
            m["path"], m["size"], m["vm_guess"], m["b78"], m["dserr"], m["ticks"],
            "%08x" % m["syszone"] if m["syszone"] is not None else None))
        if "unmeasured" in r:
            print("  UNMEASURED: %s" % r["unmeasured"])
            continue
        x = r["result"]
        if cmd == "fp8":
            print("  scope=%s tb_bound=%.0f classes=%s excluded_legit=%s filtered=%s" % (
                x["scope"], x["tb_bound"], x["classes"], x["excluded_legit"], x["filtered"]))
            for h in x["hits"]:
                print("  [FP8] %s %-18s D=%d blk=%s tag=%s off=%s unit=%s" % (
                    h["addr"], h["cls"], h["D"], h.get("block"), h.get("tag"), h.get("off"), h["unit"]))
        elif cmd == "splat":
            print("  scope=%s shape=%s min_lanes=%d min_rows=%d status=%s fitted_rows=%d (2051-function %d)" % (
                x["scope"], x["shape"], x["min_lanes"], x["min_rows"], x["status_counts"],
                x["fitted_rows"], x["fitted_rows_2051"]))
            for sig, c in sorted(x["fit_signatures"].items(), key=lambda kv: -kv[1]):
                print("  [SPLAT-SIG] runs=%d %s" % (c, sig))
            for s in x["runs"]:
                f = s["fit"]
                extra = ""
                if f["status"] in ("FIT", "PARTIAL", "WEAK"):
                    extra = " src=%s quad=%s bits=%.0f srcdom=%.1f 2051=%s sig=%s" % (
                        f["src"], f["quad_base"], f["evidence_bits"], f["source_dominance"],
                        f["lane_function_2051"], f["signature"])
                elif f.get("reason"):
                    extra = " (%s)" % f["reason"]
                print("  [SPLAT] %s rows=%d distinct=%d %s first=%s%s" % (
                    s["addr"], s["rows"], s["distinct_x"], f["status"], s["first_row"], extra))
        elif cmd == "heap":
            print("  zone=%s limit=%s blocks=%d nonbaseline_breaks=%d mp_mismatch=%d dangling=%d "
                  "free=%d free_list=%d list_not_free=%d free_not_listed=%d" % (
                      x["zone"], x["limit"], x["blocks"], x["nonbaseline_breaks"],
                      x["master_pointer_mismatch"], x["dangling_master_pointers"], x["free_blocks"],
                      x["free_list_length"], len(x["free_list_not_free"]), len(x["free_not_on_list"])))
            for b in x["breaks"]:
                print("  [BREAK] %s -> %s %s%s sig=%s hdr=%s" % (
                    b["at"], b["resync"], b["why"], " (baseline seam)" if b["baseline"] else "",
                    b["signatures"], b["hdr"]))
            print("  placements=%s" % x["placements"])
            for p in x["notable_placements"]:
                print("  [PLACE] %s %s %s %s" % (p["kind"], p["addr"], p["where"], p["unit"]))
            for s in x.get("stacks", []):
                print("  [STACK] block=%s tag=%s frames=%d" % (s["block"], s["tag"], s["frames"]))


def build_parser():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)

    def common(sp, multi=True):
        if multi:
            sp.add_argument("dumps", nargs="+", help="raw guest RAM dump(s), .bin or .gz")
        sp.add_argument("--json", action="store_true", help="one JSON document on stdout")
        sp.add_argument("--fail-on-hit", action="store_true",
                        help="exit 1 when any non-legit hit is reported")

    def tb(sp):
        sp.add_argument("--tb-hz", type=float, default=25e6, help="TimeBase Hz for the D bound")
        sp.add_argument("--tb-slack", type=float, default=1.5, help="multiplier on the TB bound")

    s = sub.add_parser("splat", help="vector splat-row runs, fitted to a source in the same dump")
    common(s)
    s.add_argument("--min-lanes", type=int, default=12, help="lanes holding the splat byte (12)")
    s.add_argument("--min-rows", type=int, default=5,
                   help="rows per run (5, as in the #2051/#2053 census; 3 admits much bitmap data)")
    s.add_argument("--min-distinct", type=int, default=2, help="distinct splat bytes per run")
    s.add_argument("--shape", choices=("dominant", "2051"), default="dominant",
                   help="2051 = legacy {X x14,Y,Z} filter (misses #2044 variants)")
    s.add_argument("--zone", action="store_true", help="scan SysZone only")
    s.add_argument("--no-fit", action="store_true")
    s.add_argument("--fit-limit", type=int, default=2000, help="runs to fit per dump")
    s.add_argument("--max-candidates", type=int, default=40_000_000,
                   help="skip a run whose rarest splat byte occurs more often than this")
    s.add_argument("--max-sources", type=int, default=2_000_000,
                   help="skip a run with more stride-matching candidate sources than this")
    s.add_argument("--max-source-dominance", type=float, default=10.0,
                   help="mean most-common-byte lanes per source quad at or above which the fit "
                        "is REPETITIVE, not FIT (10)")
    s.add_argument("--min-bits", type=float, default=64.0,
                   help="evidence (bits) a fit needs to be reported FIT rather than WEAK")

    f = sub.add_parser("fp8", help="{x,0,D} TimeBase-double units, classified by owning block")
    common(f)
    tb(f)
    f.add_argument("--include-legit", action="store_true", help="also list STACK (legit) hits")
    f.add_argument("--no-filter", action="store_true", help="skip D%%1024 / double-like-x filters")
    f.add_argument("--all-ram", action="store_true", help="scan all RAM, not only SysZone")
    f.add_argument("--recurrence", type=int, default=3,
                   help="with >= N dumps, drop D values/addresses recurring in >= N dumps (3)")

    h = sub.add_parser("heap", help="SysZone integrity walk and signature placement")
    common(h)
    tb(h)
    h.add_argument("--min-lanes", type=int, default=12)
    h.add_argument("--stacks", action="store_true", help="add the back-chain stack census")

    lf = sub.add_parser("lanefit", help="per-lane source offsets for a known region")
    lf.add_argument("dump")
    lf.add_argument("--dst", type=_int, required=True)
    lf.add_argument("--len", type=_int, required=True, dest="length")
    lf.add_argument("--src", type=_int, required=True)
    lf.add_argument("--src-dump")
    lf.add_argument("--window", type=int, default=48)
    lf.add_argument("--json", action="store_true")

    e = sub.add_parser("extent", help="victim-vs-controls extent and alignment")
    e.add_argument("dump")
    e.add_argument("--controls", nargs="+", required=True)
    e.add_argument("--start", type=_int, required=True)
    e.add_argument("--len", type=_int, required=True, dest="length")
    e.add_argument("--json", action="store_true")
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)
    if np is None:
        print("UNMEASURED: numpy is not installed; this scanner needs it (pip install numpy)")
        return 2
    try:
        if args.cmd == "lanefit":
            d = Dump(args.dump)
            sd = Dump(args.src_dump) if args.src_dump else d
            res = lanefit(d, sd, args.dst, args.length, args.src, args.window)
            print(json.dumps(res, indent=1) if args.json else "\n".join(
                ["LANEFIT: dst=%s rows=%d src=%s (%s)" % (res["dst"], res["rows"], res["src"],
                                                          res["src_dump"])] +
                ["  lane %2s: %s" % (i, v if v else "UNEXPLAINED") for i, v in res["lanes"].items()]))
            return 0
        if args.cmd == "extent":
            res = extent(Dump(args.dump), [Dump(c) for c in args.controls], args.start, args.length)
            print(json.dumps(res, indent=1) if args.json else "EXTENT: %s" % res)
            return 0
    except Unmeasured as ex:
        print("UNMEASURED: %s" % ex)
        return 2

    fn = dict(splat=scan_splat, fp8=scan_fp8, heap=scan_heap)[args.cmd]
    out, any_unmeasured = [], False
    for path in args.dumps:
        try:
            d = Dump(path)
        except Unmeasured as ex:
            out.append(dict(meta=dict(path=path, size=0, vm_guess="unknown", b78=None, dserr=None,
                                      ticks=None, syszone=None), unmeasured=str(ex)))
            any_unmeasured = True
            continue
        try:
            out.append(dict(meta=d.meta(), result=fn(d, args)))
        except Unmeasured as ex:
            out.append(dict(meta=d.meta(), unmeasured=str(ex)))
            any_unmeasured = True
    note = None
    if args.cmd == "fp8":
        measured = [r["result"] for r in out if "result" in r]
        if len(measured) >= args.recurrence:
            apply_recurrence(measured, args.recurrence)
        else:
            note = ("recurrence filter NOT applied (%d dump(s) < --recurrence %d); recurring "
                    "constants and fixed legit slots may remain" % (len(measured), args.recurrence))
    res = dict(command=args.cmd, dumps=out, note=note)
    if args.json:
        print(json.dumps(res, indent=1))
    else:
        _print_text(args.cmd, res)
        if note:
            print("RAMSCAN-NOTE: " + note)
    hits = 0
    for r in out:
        x = r.get("result", {})
        if args.cmd == "fp8":
            hits += sum(1 for h in x.get("hits", []) if not h["legit"])
        elif args.cmd == "splat":
            hits += x.get("status_counts", {}).get("FIT", 0)
        elif args.cmd == "heap":
            hits += x.get("nonbaseline_breaks", 0) + x.get("master_pointer_mismatch", 0)
    print("RAMSCAN-SUMMARY: command=%s dumps=%d unmeasured=%d hits=%d" % (
        args.cmd, len(out), sum(1 for r in out if "unmeasured" in r), hits),
        file=sys.stderr if args.json else sys.stdout)
    if any_unmeasured:
        return 2
    return 1 if (args.fail_on_hit and hits) else 0


if __name__ == "__main__":
    sys.exit(main())
