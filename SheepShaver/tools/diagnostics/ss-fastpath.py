#!/usr/bin/env python3
"""Was the JIT dispatch fast path live in this boot log?  (#3110)

Every inline jump-cache probe returns to the C dispatcher while the dispatch
observer mask (ns_dispatch_observe.h) is non-zero.  One armed diagnostic
therefore turns the jump cache off for the whole run and puts every block on
the cold observer path.  The guest still boots and still passes; it is only
slower, and nothing about the outcome says so.  This tool reads a boot.log and
says which state the run was in, so a slowed run is not used as a baseline.

States
  LIVE        probe hits outnumber observer-mask misses
  OFF         observer-mask misses outnumber hits (an observer held the mask)
  DISABLED    the jump cache was switched off (NS_JIT_JUMP_CACHE=0)
  UNMEASURED  no usable receipt, or too few probes to call

Evidence, best first: the emulator's own `[JIT-FASTPATH] when=exit` line; the
`[JIT-ILOOKUP]` / `[JIT-ILOOKUP-ARENA]` / `[JIT-ILOOKUP-RAM] phase=exit` counters
(binaries that predate the verdict line); the last `[HB` line's `ilk_hits=`,
`ilk_arena_hits=`, `ilk_ram_hits=` and `ilk_ram_ir0_hits=` (a killed run).  RAM-target hits
(#2927 C4 stage 4, both the IR=1 `hits=` and the #3218 IR=0 arm's `hits_ir0=`) are probe hits
like the others; the LIVE/OFF rule is unchanged.

What it does NOT establish: how much slower an OFF run was (compare matched
arms), that a LIVE run had no observer armed for part of it, or anything about
a log it was not given.  A log without an exit receipt is judged from the last
heartbeat only, and says so.

Exit status: 0 always, unless --require-live is given and a log is not LIVE (1).
"""
import argparse
import re
import sys
from pathlib import Path

MIN_PROBES = 1_000_000   # as JIT_FASTPATH_MIN_PROBES in ppc-jit.cpp
HB_MIN_BLOCKS_M = 50     # heartbeat-only: C dispatches (millions) before zero hits means OFF

# Mask bit -> what arms it.  Bit names are ns_dispatch_observe.h's, without NS_DOBS_.
# test_ss_fastpath.py fails when a header bit has no row here.
BIT_HINTS = {
    "IJIT": "NS_M18 ijit owner forced-exact route",
    "IWIN": "NS_M18_INTERP_WINDOW",
    "JIT_VERIFY": "NS_JIT_VERIFY",
    "FL_FETCH": "#1621 S0 flat-fetch lane note",
    "Q7": "#1621 Q7 MemRetry census",
    "CHAIN_LOG": "NS_JIT_CHAIN_LOG",
    "SEED": "NS_SEED_MEM (PC-triggered)",
    "SNAPSHOT": "NS_M18_SNAPSHOT_AT",
    "BLOCK_OBS": "an NS_M18 block-observer bank (reach latch, r24 ring, 68k tracers)",
    "PK": "#2847 PkBlockHook",
    "BOMBPC": "bomb-PC ring",
    "MIXEDMODE": "MixedMode resume join",
    "XCUR": "NS_M18_XCUR_TRACE",
    "PROBE68K": "NS_PROBE_68K / systraj recorder",
    "NM_TRACE": "NS_NM_TRACE",
    "JSRL": "NS_M18_JSR_LEDGER",
    "FW": "NS_M18_FRAME_WATCH",
    "DW": "NS_M18_DWELL_WORK",
    "VH": "NS_M18_VECTOR_HIST",
    "VMCS": "NS_M18_VM_CS_BRACKET",
    "BOOT_PHASE": "NS_BOOT_PHASES",
    "IRING": "NS_INTERP_RING",
    "ATA_ACCEPT": "NS_M18_ATA_ACCEPT",
    "RUNTIME_PC": "NS_RUNTIME_PC_PROBE",
    "PROBE_PC": "NS_PROBE_PC",
    "JIT_PROFILE": "NS_JIT_PROFILE",
    "ICOUNT_VERIFY": "NS_ICOUNT_EXACT=verify",
    "GUEST_TICKS": "the guest Ticks latch has not fired yet (normal early in a boot)",
    "WP4_DEC_FRAME": "NS_WP4_DEC_FRAME, until the sampled DEC handler boundary",
    "WP4_PROGRAM": "NS_WP4_PROGRAM_WITNESS, during its bounded program-entry window",
    "WP4_EXT": "NS_WP4_EXT_TRIAL, while it observes an external interrupt",
    "FORCED": "NS_DISPATCH_OBSERVE_FORCE=1",
}

# Retired mask bits kept so historical boot logs remain readable.
RETIRED_BIT_HINTS = {
    "TRACK_PC": "retired in #3161 (pre-#3161 block-PC tracking; replaced by access-time "
                "guest PC resolution with no dispatch observer bit)",
    "NATIVE_AB": "retired in #3380 (unused DATA_MMU native A/B test fixture)",
    "RAGE128PS": "retired in #98 3A (was NS_M18_RAGE128PS_PRODUCER_TRACE)",
    "V0213": "retired in #98 3A (was NS_M18_V0213_ATA_REQUEST_TRACE)",
    "POST_MR": "retired in #98 3A (was NS_M18_POST_MAKEREADY_JOIN)",
    "FE06": "retired in #98 3A (was C5 FE06 helper receipt / segment digest)",
    "PAYLOAD": "retired in #98 3A (was VM payload outcome poll)",
    "F2043": "retired in #98 3A (was #2043 fetch check)",
}

VERDICT = re.compile(
    r"^\[JIT-FASTPATH\] when=exit state=(?P<state>[A-Z]+) probe_hits=(?P<hits>\d+) "
    r"probe_miss_mask=(?P<miss>\d+) mask_miss_pct=\S+ held_now=(?P<now>\S+) "
    r"held_while_off=(?P<seen>\S+?) off_checks=(?P<hbs>\d+)", re.M)
WARN = re.compile(r"^\[JIT-FASTPATH\] WARN state=OFF when=hb held=(?P<held>\S+)", re.M)
ILK = re.compile(r"^\[JIT-ILOOKUP\] phase=exit armed=(?P<armed>\d) .*? hits=(?P<hits>\d+) .*?"
                 r"miss_mask=(?P<miss>\d+)", re.M)
ARENA = re.compile(r"^\[JIT-ILOOKUP-ARENA\] phase=exit armed=\d sites_bclr=\d+ hits=(?P<hits>\d+) "
                   r"miss_range=\d+ miss_mask=(?P<miss>\d+)(?:.*? bcctr_hits=(?P<chits>\d+) "
                   r"bcctr_miss_range=\d+ bcctr_miss_mask=(?P<cmiss>\d+))?", re.M)
# #2927 C4 stage 4: the RAM-target stub's line (hits; its mask misses are probes the mask sent to C).
# #3218: the IR=0 arm's hits follow stub_words= as hits_ir0= (absent on older binaries).
RAM = re.compile(r"^\[JIT-ILOOKUP-RAM\] phase=exit armed=\d sites_bclr=\d+ hits=(?P<hits>\d+) "
                 r"miss_not_ram=\d+ miss_mask=(?P<miss>\d+) (?:.*? hits_ir0=(?P<hits_ir0>\d+))?", re.M)
# Heartbeat time prints as "30s" below 120 s and "14m" from then on; blocks= prints as a bare
# count below 10M, "812M", or "12.3G" from 10G (jit-heartbeat.hpp hb_fmt_time / hb_fmt_count).
HB = re.compile(r"^\[HB \d+[sm]\] blocks=(?P<blocks>\d+(?:\.\d+)?)(?P<unit>[MG]?) .*? "
                r"ilk_hits=(?P<hits>\d+)(?: ilk_arena_hits=(?P<ahits>\d+))?(?: ilk_ram_hits=(?P<rhits>\d+))?"
                r"(?: ilk_ram_ir0_hits=(?P<r0hits>\d+))?(?:\(blocks=C-dispatches\))?(?: fastpath=OFF\((?P<held>[^)]*)\))?", re.M)


def hb_blocks_millions(match):
    scale = {"": 1e-6, "M": 1.0, "G": 1000.0}[match.group("unit")]
    return float(match.group("blocks")) * scale


def state_for(hits, miss, armed=True):
    """The emulator's rule (ppc-jit.cpp jit_fastpath_state)."""
    if not armed:
        return "DISABLED"
    if hits + miss < MIN_PROBES:
        return "UNMEASURED"
    return "OFF" if miss > hits else "LIVE"


def names(field):
    return [] if field in (None, "", "none") else field.split(",")


def classify(text):
    """Return {state, source, hits, miss, held, note} for one boot log's text."""
    held = []
    for m in WARN.finditer(text):
        held += [n for n in names(m.group("held")) if n not in held]
    verdicts = list(VERDICT.finditer(text))
    if verdicts:
        m = verdicts[-1]
        for n in names(m.group("seen")) + (names(m.group("now")) if m.group("state") == "OFF" else []):
            if n not in held:
                held.append(n)
        return {"state": m.group("state"), "source": "[JIT-FASTPATH] exit line",
                "hits": int(m.group("hits")), "miss": int(m.group("miss")), "held": held,
                "note": f"{m.group('hbs')} heartbeat check(s) found it OFF"}
    ilk = list(ILK.finditer(text))
    if ilk:
        m = ilk[-1]
        hits, miss = int(m.group("hits")), int(m.group("miss"))
        arena = list(ARENA.finditer(text))
        if arena:
            a = arena[-1]
            hits += int(a.group("hits")) + int(a.group("chits") or 0)
            miss += int(a.group("miss")) + int(a.group("cmiss") or 0)
        ram = list(RAM.finditer(text))
        if ram:
            r = ram[-1]
            hits += int(r.group("hits")) + int(r.group("hits_ir0") or 0)
            miss += int(r.group("miss"))
        return {"state": state_for(hits, miss, m.group("armed") == "1"),
                "source": "[JIT-ILOOKUP] exit counters (binary predates [JIT-FASTPATH])",
                "hits": hits, "miss": miss, "held": held,
                "note": "the held bits were not printed by this binary" if not held else ""}
    hbs = list(HB.finditer(text))
    if hbs:
        m = hbs[-1]
        hits = (int(m.group("hits")) + int(m.group("ahits") or 0) + int(m.group("rhits") or 0) +
                int(m.group("r0hits") or 0))
        blocks = hb_blocks_millions(m)
        for n in names(m.group("held")):
            if n not in held:
                held.append(n)
        # The last heartbeat's own suffix is the emulator's judgement of its last interval, so
        # it outranks cumulative hits: a run that went OFF late still has early hits.
        if m.group("held") is not None:
            state = "OFF"
        elif hits >= MIN_PROBES:
            state = "LIVE"
        elif hits == 0 and blocks >= HB_MIN_BLOCKS_M:
            state = "OFF"
        else:
            state = "UNMEASURED"
        return {"state": state, "source": "last [HB] line only (no exit receipt)",
                "hits": hits, "miss": None, "held": held,
                "note": f"judged at the last heartbeat ({blocks:,.0f}M C dispatches); "
                        "mask misses unprinted"}
    return {"state": "UNMEASURED", "source": "no receipt", "hits": None, "miss": None, "held": held,
            "note": "no [JIT-FASTPATH], [JIT-ILOOKUP] or [HB] line (interpreter run, or not a boot log)"}


def render(path, result):
    lines = [f"JIT-FASTPATH {result['state']}  {path}",
             f"  evidence: {result['source']}"]
    if result["hits"] is not None:
        miss = "unprinted" if result["miss"] is None else f"{result['miss']:,}"
        lines.append(f"  probe hits: {result['hits']:,}   observer-mask misses: {miss}")
    if result["note"]:
        lines.append(f"  note: {result['note']}")
    for bit in result["held"]:
        hint = BIT_HINTS.get(bit) or RETIRED_BIT_HINTS.get(bit, "unknown bit; see ns_dispatch_observe.h")
        lines.append(f"  held: {bit} -- {hint}")
    if result["state"] == "OFF":
        lines.append("  => every JIT block returned to the C dispatcher; this run is slower than the "
                     "product. Do not use it as a speed baseline.")
        lines.append("     See SheepShaver/docs/DIAGNOSTICS.md, \"JIT fast path\".")
    return "\n".join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("log", nargs="+", type=Path)
    parser.add_argument("--require-live", action="store_true",
                        help="exit 1 unless every log is LIVE")
    args = parser.parse_args(argv)
    ok = True
    for path in args.log:
        try:
            text = path.read_text(errors="replace")
        except OSError as exc:
            print(f"JIT-FASTPATH UNMEASURED  {path}\n  note: unreadable: {exc}")
            ok = False
            continue
        result = classify(text)
        print(render(path, result))
        ok = ok and result["state"] == "LIVE"
    return 1 if args.require_live and not ok else 0


if __name__ == "__main__":
    sys.exit(main())
