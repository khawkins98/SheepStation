#!/usr/bin/env python3
"""
ss-tracedb.py — shared library for the L3 guest-store TRACE DATABASE ("boot once, ask forever").

Operation NewSheep diagnostic tooling (part of the diagnostic-codex-loop). Read-only w.r.t.
the guest. Not stock SheepShaver. This is the schema + I/O + address-map library imported by:
  - ss-tracedb-capture-qemu.py  (capture half: QEMU memwatch [MEMWATCH] log -> trace DB)
  - ss-trajdiff.py              (--oracle-tracedb store landmarks)
The query CLI, HEAVY fold and region-diff tools of this lane were retired in #3646; this
library stays because the two consumers above still import it.

WHY THIS EXISTS (docs/DEBUG-TOOLING-LEVELS.md "L3 flagship"):
    #101 recon is dominated by ~45s-per-hypothesis RE-BOOTS. A trace DB turns "N boots" into
    "1 capture + N queries": stream every guest store in a watched REGION SET to an on-disk log
    once, then answer "who wrote this cell / what produced this value / what did this region
    look like at landmark X" as offline QUERIES. regiondiff becomes a VIEW over it.

SCHEMA — on-disk format is JSON-LINES (.jsonl), one JSON object per line:
    line 1     : the META header      {"_meta": {...}}   (see META_KEYS below)
    lines 2..N : one STORE record each {"seq","addr","value","writer_pc_ss","writer_virt",
                                        "writer_subsystem","r24","rung","landmark","rig","sz"}

  STORE record fields:
    seq              int    monotonic capture order (0-based). The primary temporal axis.
    addr             str    guest store target, hex "0x........" (4-byte cell granularity)
    value            str    stored value, hex
    writer_pc_ss     str    writer PC mapped into SS address space (see virt_to_ss); None if
                            the writer is un-mappable RAM
    writer_virt      str    raw writer PC in the capturing rig's space (hex)
    writer_subsystem str    coarse cluster: "arena-mixedmode" | "rom-0xNN" | "ram-0xNN"
    r24              str    the DR 68k PC when known (HEAVY only); None on QEMU
    rung             int    coarse boot-rung ordinal when known; else None
    landmark         str    behavioral landmark active at this store when known; else None
    rig              str    "qemu" | "heavy"  (which oracle produced the record)
    sz               int    store width in bytes

  META header (_meta):
    rig, source, region_set (list of "0xLO:0xHI"), landmarks ({name: seq}), captured_utc,
    store_count, note. `landmarks` maps a NAMED behavioral landmark to the seq at which it
    first became true — this is how "last <addr> before <landmark>" resolves a name to a seq.

TRUTH PROTOCOL (this file's calibration contract — never fabricate a match):
    A query answer must distinguish three cases and the query layer relies on these helpers:
      1. addr is OUTSIDE the captured region set     -> "uncaptured-region"  (we never watched it)
      2. addr is INSIDE the region set, but no store  -> "no-store-in-capture" (watched, nobody wrote)
      3. addr is INSIDE the region set, >=1 store      -> real answer
    Only case 3 is a positive result. Cases 1 and 2 are first-class honest answers, NOT "ok".
    (Learned from the regiondiff no-QEMU-column false-comfort bug: never say "match/ok" when no
    data was captured for the thing asked about.)

ADDRESS MAP — QEMU is a BEHAVIORAL oracle only, NOT an MMIO/address oracle. But a guest-STORE
writer PC, mapped virt->SS, IS valid cross-rig evidence (the map ss-trajdiff.py also uses):
    ROM window : SS = virt - 0xffc00000 + 0x50000000   (QEMU mac99 ROMBase -> our ROMBase)
    arena      : 0x68000000..0x680fffff is loader-built at the SAME VA on both rigs (DR68k /
                 MixedMode emulator, no ROM rebase) -> identity-mapped, a first-class SS producer
    other RAM  : no ROM analogue -> writer_pc_ss = None, tagged subsystem "ram-0xNN"
"""

import json, re, time, subprocess, os

# ---- address map (kept in lockstep with ss-trajdiff.py) ----
ROM_QEMU_BASE = 0xffc00000
ROM_SS_BASE   = 0x50000000
ROM_WINDOW_HI = 0xffffffff
ARENA_LO      = 0x68000000
ARENA_HI      = 0x680fffff

# PROVENANCE keys (staleness):
#   build_sha : the SheepShaver build a HEAVY capture reflects (None for a QEMU oracle capture).
#   rom_id    : the ROM a QEMU oracle capture reflects (the near-immutable reference key).
#   config    : the gate-set / boot config the capture ran under.
# A HEAVY DB is stale once build_sha != current HEAD; a QEMU DB keys staleness on rom_id (rarely trips).
META_KEYS = ("rig", "source", "region_set", "landmarks", "captured_utc",
             "store_count", "note", "build_sha", "rom_id", "config")


def git_head_sha():
    """Short SHA of the current repo HEAD, or None if unavailable."""
    try:
        here = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
        out = subprocess.run(["git", "-C", here, "rev-parse", "--short", "HEAD"],
                             capture_output=True, text=True, timeout=5)
        return out.stdout.strip() or None if out.returncode == 0 else None
    except Exception:
        return None


def virt_to_ss(v):
    """Map a rig writer PC (int) to an SS-space address string, or None if un-mappable RAM.
    Returns the clean address (no suffix); use writer_subsystem() for the cluster tag."""
    if v is None:
        return None
    if ARENA_LO <= v <= ARENA_HI:
        return "0x%08x" % v                       # identity-mapped arena producer
    if ROM_QEMU_BASE <= v <= ROM_WINDOW_HI:
        return "0x%08x" % (v - ROM_QEMU_BASE + ROM_SS_BASE)
    return None                                    # heap/RAM writer: no ROM analogue


def writer_subsystem(v):
    """Coarse subsystem cluster for a writer PC (int). Answers 'how many independent MACHINES'
    (not just routines) cover a set of stores — the #101/#165 cut-set scope question."""
    if v is None:
        return "unknown"
    if ARENA_LO <= v <= ARENA_HI:
        return "arena-mixedmode"
    if ROM_QEMU_BASE <= v <= ROM_WINDOW_HI:
        return "rom-0x%02x" % (((v - ROM_QEMU_BASE) >> 16) & 0xff)
    return "ram-0x%02x" % ((v >> 16) & 0xff)


class Store:
    """One captured guest store. Thin typed view over the on-disk JSON record."""
    __slots__ = ("seq", "addr", "value", "writer_pc_ss", "writer_virt",
                 "writer_subsystem", "r24", "rung", "landmark", "rig", "sz")

    def __init__(self, d):
        self.seq = d["seq"]
        self.addr = int(d["addr"], 16)
        self.value = int(d["value"], 16)
        self.writer_pc_ss = d.get("writer_pc_ss")
        self.writer_virt = int(d["writer_virt"], 16) if d.get("writer_virt") else None
        self.writer_subsystem = d.get("writer_subsystem")
        self.r24 = int(d["r24"], 16) if d.get("r24") else None
        self.rung = d.get("rung")
        self.landmark = d.get("landmark")
        self.rig = d.get("rig")
        self.sz = d.get("sz", 4)

    def as_dict(self):
        return {
            "seq": self.seq,
            "addr": "0x%08x" % self.addr,
            "value": "0x%08x" % self.value,
            "writer_pc_ss": self.writer_pc_ss,
            "writer_virt": ("0x%08x" % self.writer_virt) if self.writer_virt is not None else None,
            "writer_subsystem": self.writer_subsystem,
            "r24": ("0x%08x" % self.r24) if self.r24 is not None else None,
            "rung": self.rung,
            "landmark": self.landmark,
            "rig": self.rig,
            "sz": self.sz,
        }


def make_record(seq, addr, value, writer_virt, rig, sz=4, r24=None, rung=None, landmark=None):
    """Build one on-disk store record dict from raw ints (the capture-side constructor)."""
    return {
        "seq": seq,
        "addr": "0x%08x" % addr,
        "value": "0x%08x" % (value & 0xffffffff),
        "writer_pc_ss": virt_to_ss(writer_virt),
        "writer_virt": ("0x%08x" % writer_virt) if writer_virt is not None else None,
        "writer_subsystem": writer_subsystem(writer_virt),
        "r24": ("0x%08x" % r24) if r24 is not None else None,
        "rung": rung,
        "landmark": landmark,
        "rig": rig,
        "sz": sz,
    }


class TraceDB:
    """In-memory view of a trace DB. Loads a .jsonl file (meta header + store records) and
    provides the region-set membership check the truth protocol depends on."""

    def __init__(self, meta, stores):
        self.meta = meta
        self.stores = stores                       # list[Store], seq-ordered
        # Parsed region set: list of (lo, hi) inclusive.
        self._regions = []
        for spec in meta.get("region_set", []):
            lo_s, _, hi_s = spec.partition(":")
            self._regions.append((int(lo_s, 16), int(hi_s, 16)))

    def staleness(self):
        """Provenance/staleness check. Never serve a stale
        HEAVY DB silently. Returns {stale, verdict, reason, build_sha, head_sha, rom_id}.
        - HEAVY DB: stale when its build_sha != current repo HEAD (like check-build-fresh.sh).
        - QEMU DB : the golden-model reference; keyed on rom_id, rarely stale — reported, not warned.
        - No provenance stamp at all -> 'unknown' (untrusted), never a false 'fresh'."""
        rig = (self.meta.get("rig") or "").lower()
        bsha = self.meta.get("build_sha")
        rom  = self.meta.get("rom_id")
        head = git_head_sha()
        if rig == "heavy":
            if not bsha:
                return {"stale": None, "verdict": "unknown",
                        "reason": "HEAVY DB carries no build_sha provenance -> cannot verify freshness; recapture.",
                        "build_sha": None, "head_sha": head, "rom_id": rom}
            if head and bsha != head:
                return {"stale": True, "verdict": "STALE",
                        "reason": "HEAVY DB built at %s but repo HEAD is %s -> recapture (one boot)." % (bsha, head),
                        "build_sha": bsha, "head_sha": head, "rom_id": rom}
            return {"stale": False, "verdict": "fresh",
                    "reason": "HEAVY DB build_sha matches HEAD (%s)." % (bsha,),
                    "build_sha": bsha, "head_sha": head, "rom_id": rom}
        # QEMU / oracle capture: reference, keyed on rom_id.
        if not rom:
            return {"stale": None, "verdict": "unknown",
                    "reason": "oracle DB carries no rom_id provenance -> cannot key freshness.",
                    "build_sha": bsha, "head_sha": head, "rom_id": None}
        return {"stale": False, "verdict": "reference",
                "reason": "QEMU golden-model reference (rom_id=%s); refresh only on ROM/region change." % (rom,),
                "build_sha": bsha, "head_sha": head, "rom_id": rom}

    # ---- construction ----
    @classmethod
    def load(cls, path):
        meta, stores = None, []
        with open(path, errors="replace") as f:
            for ln in f:
                ln = ln.strip()
                if not ln:
                    continue
                d = json.loads(ln)
                if "_meta" in d:
                    meta = d["_meta"]
                    continue
                stores.append(Store(d))
        if meta is None:
            raise ValueError("%s has no _meta header line — not a trace DB" % path)
        stores.sort(key=lambda s: s.seq)
        return cls(meta, stores)

    # ---- region-set membership (truth-protocol core) ----
    def in_region_set(self, addr):
        """True if addr falls inside ANY watched region. If the DB declares no region set
        (empty), we cannot assert coverage -> return None (unknown), never a false True."""
        if not self._regions:
            return None
        return any(lo <= addr <= hi for lo, hi in self._regions)

    def coverage_verdict(self, addr):
        """Return one of: 'uncaptured-region' | 'no-store-in-capture' | 'captured' |
        'coverage-unknown'. This is THE honesty gate the query layer routes point-answers
        through — a watched-but-unwritten cell must never read as the same as a captured one."""
        inr = self.in_region_set(addr)
        if inr is False:
            return "uncaptured-region"
        if any(s.addr == addr for s in self.stores):
            return "captured"
        return "no-store-in-capture" if inr else "coverage-unknown"

    # ---- landmark resolution ----
    def resolve_landmark(self, name_or_seq):
        """Resolve a landmark NAME (from meta.landmarks) or a raw seq/hex to an int seq.
        Returns (seq, resolved_from) or (None, reason) if unresolvable."""
        lm = self.meta.get("landmarks", {}) or {}
        if isinstance(name_or_seq, int):
            return name_or_seq, "seq"
        if name_or_seq in lm:
            return lm[name_or_seq], "landmark:%s" % name_or_seq
        try:
            return (int(name_or_seq, 0) if name_or_seq.lower().startswith("0x")
                    else int(name_or_seq)), "seq"
        except (ValueError, AttributeError):
            return None, "unknown-landmark:%s (known: %s)" % (
                name_or_seq, ", ".join(sorted(lm)) or "none")

    # ---- query primitives ----
    def stores_to(self, addr):
        return [s for s in self.stores if s.addr == addr]

    def stores_with_value(self, value):
        return [s for s in self.stores if s.value == value]

    def region_snapshot(self, base, size, upto_seq=None):
        """Reconstruct {cell_addr: last Store <= upto_seq} for [base, base+size).
        Cells with no qualifying store are ABSENT from the dict (caller reports honestly)."""
        snap = {}
        for s in self.stores:
            if upto_seq is not None and s.seq > upto_seq:
                continue
            if base <= s.addr < base + size:
                cur = snap.get(s.addr)
                if cur is None or s.seq > cur.seq:
                    snap[s.addr] = s
        return snap


def open_writer(path, meta):
    """Return a small helper that streams store records to a .jsonl, writing the _meta header
    first. Use as: w = open_writer(path, meta); w.write(rec); ...; w.close()."""
    fh = open(path, "w")
    fh.write(json.dumps({"_meta": meta}) + "\n")

    class _W:
        def __init__(self, fh):
            self.fh = fh
            self.n = 0

        def write(self, rec):
            self.fh.write(json.dumps(rec) + "\n")
            self.n += 1

        def close(self):
            self.fh.close()

    return _W(fh)


def utc_now():
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
