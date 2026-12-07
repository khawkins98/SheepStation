#!/usr/bin/env python3
"""s4-chain-probe.py — S4 interrupt-delivery chain analyzer (Operation NewSheep, Track A).

Parses a HEAVY NewWorld boot log and reports how far the S4 chain got:

  NK EXT delivered -> CGRP gate (0x50314880) -> NK service routine (0x503148e0)
  -> cr2 set on rfi-return -> 68k L1 autovector [0x64]=0x5000ed08 -> OP_IRQ -> Ticks

Every stage is read from an EXISTING instrument line, so this is reusable for any
S4 frontier boot. It does NOT boot anything — feed it a boot.log (stderr capture).

Usage:
  s4-chain-probe.py LOG [LOG ...]          # one table per log
  s4-chain-probe.py --compare A.log B.log  # side-by-side A/B/C table
"""
import re, sys, argparse

# stage marker -> (regex, kind) ; kind: 'last_int' takes last int group, 'count' counts matches
PATTERNS = {
    "dr68k_started":   (re.compile(r"\[DR68K\] first instruction"), "count"),
    "delivered_ext":   (re.compile(r"delivered_ext=(\d+)"), "last_int"),
    "delivered_dec":   (re.compile(r"delivered_dec=(\d+)"), "last_int"),
    "delivered_sc":    (re.compile(r"delivered_sc=(\d+)"), "last_int"),
    "delivered_prog":  (re.compile(r"delivered_program=(\d+)"), "last_int"),
    "program_max":     (re.compile(r"program_max=(\d+)"), "last_int"),
    "dec_expiries":    (re.compile(r"dec_expiries=(\d+)"), "last_int"),
    "hostirq_edges":   (re.compile(r"host-irq:.*edges=(\d+)"), "last_int"),
    "hostirq_consumed":(re.compile(r"host-irq:.*consumed=(\d+)"), "last_int"),
    # scaffold: did we force the CGRP gate, and were the downstream guards empty?
    "cgrp_forced":     (re.compile(r"\[TEST-CGRP\].*forced"), "count"),
    "cgrp_empty_tbl":  (re.compile(r"EMPTY handler table"), "count"),
    "cgrp_populated":  (re.compile(r"handler table POPULATED"), "count"),
    # DR real interrupt-take source: [EDP+0x71] pending level (scaffold read-only log).
    # DR (0x6806d248) takes level-1 iff [EDP+0x71] > (68k SR & 7); cr2 is IRRELEVANT.
    "edp71_pending":   (re.compile(r"\[TEST-S4-EDP\].*pending-level=(\d+)"), "last_int"),
    # cr2 handoff (NS_CR2_TRACE)
    "cr2_ret_seen":    (re.compile(r"\[CR2\] rfi-return"), "count"),
    "cr2lt_set":       (re.compile(r"\[CR2\] rfi-return.*cr2lt=1"), "count"),
    # richer rfi-survival instrument (ppc-execute NS_CR2_TRACE): every rfi during
    # an EXT injection, with cr2 survival + the 68k SR IPL mask (mask=r25&7).
    "cr2rfi_seen":     (re.compile(r"\[CR2-RFI\]"), "count"),
    "cr2rfi_lt_set":   (re.compile(r"\[CR2-RFI\].*cr2lt=1"), "count"),
    "cr2rfi_permit":   (re.compile(r"\[CR2-RFI\].*cr2lt=1.*SR-VALID.*PERMITTED"), "count"),
    # 68k L1 autovector target + OP_IRQ terminus
    "opirq_reached":   (re.compile(r"\[IRQ-TRACE\] OP_IRQ #\d+ REACHED"), "count"),
    "opirq_nw_jsr":    (re.compile(r"\[OP_IRQ_NW\] JSR caller"), "count"),
    "ed08_probe":      (re.compile(r"\[PROBE 0x5000ed08"), "count"),
    "svc_probe":       (re.compile(r"\[PROBE 0x(?:5031|00f1)48e0"), "count"),
}

def parse(path):
    r = {k: (0 if kind == "count" else None) for k, (_, kind) in PATTERNS.items()}
    emul = {}
    try:
        with open(path, "r", errors="replace") as f:
            for line in f:
                for k, (rx, kind) in PATTERNS.items():
                    m = rx.search(line)
                    if not m:
                        continue
                    if kind == "count":
                        r[k] += 1
                    else:
                        r[k] = int(m.group(1))
                if line.startswith("EMULOP-COUNTS:"):
                    for op, n in re.findall(r"(\d+)=(\d+)", line):
                        emul[int(op)] = int(n)  # keep last dump (cumulative)
    except FileNotFoundError:
        print(f"!! not found: {path}", file=sys.stderr)
        return None, {}
    # OP_IRQ = enum OP_IRQ (op 40 per NS_EMULOP_COUNTS convention); OP_IRQ_NW appended later.
    r["op_irq_emul40"] = emul.get(40, 0)
    return r, emul

def verdict(r):
    """Return the furthest chain stage reached + the block point."""
    if not r["dr68k_started"]:
        return "S2 NOT reached", "68k DR emulator never started"
    de = r["delivered_ext"] or 0
    if de == 0:
        return "S4 stage 0", "no EXT delivered to NK (source/gate upstream)"
    opirq = (r["opirq_reached"] or 0) + (r["op_irq_emul40"] or 0) + (r["opirq_nw_jsr"] or 0)
    if opirq > 0:
        return "S4 COMPLETE", "OP_IRQ fired -> ROM increments Ticks (chain end-to-end)"
    # EXT delivered, OP_IRQ never fired. NB: CGRP.CpuCount=1 is HEALTHY (uniprocessor)
    # and PIH runs (Track B, NK source NKInit.s:933 / NKInterrupts.s:2428) — CGRP is
    # NOT the block. The block is downstream of PIH.
    permit = r["cr2rfi_permit"] or 0
    lt = r["cr2rfi_lt_set"] or 0
    if r["edp71_pending"] == 0:
        return ("S4 root PINNED: [EDP+0x71] pending level = 0",
                "the DR interrupt-take check (0x6806d248) is [EDP+0x71] > (68k SR&7); "
                "pending=0 -> never taken, cr2 irrelevant. Fix = post the pending level "
                "into [EDP+0x71] (PIH / PIC-source path).")
    if r["cgrp_forced"]:
        return ("CGRP-count negative control: INERT (as expected)",
                "forcing CpuCount>=2 diverts a UP box to the SMP/IPI path; OP_IRQ still 0 "
                "-> intervention-confirms CGRP count is NOT the S4 lever (agrees with the "
                "NK-source refutation). Real block is downstream of PIH.")
    return ("S4 blocked DOWNSTREAM of PIH (PIC source / SR mask)",
            f"EXT delivered {de}x, PIH runs, but 68k level-1 never posts to OP_IRQ. "
            f"cr2lt=1 on {lt} rfi samples, only {permit} with SR permitting -> the 68k SR "
            f"IPL mask (mask=r25&7) and/or the PIC pending source is the block, NOT CGRP.")

ROWS = [
    ("68k DR started",     "dr68k_started"),
    ("program_max",        "program_max"),
    ("dec_expiries",       "dec_expiries"),
    ("EXT delivered",      "delivered_ext"),
    ("host-irq edges",     "hostirq_edges"),
    ("host-irq consumed",  "hostirq_consumed"),
    ("[EDP+0x71] pending lvl","edp71_pending"),  # THE DR interrupt source; 0 = nothing pending (root)
    ("CGRP CpuCount forced","cgrp_forced"),      # negative control (see verdict)
    ("svc 48e0 probe(JITonly)","svc_probe"),     # ~always 0: NK is interpreted, probe is JIT-only
    ("cr2 rfi-returns",    "cr2_ret_seen"),
    ("  cr2lt SET",        "cr2lt_set"),
    ("CR2-RFI samples",    "cr2rfi_seen"),
    ("  cr2lt=1",          "cr2rfi_lt_set"),
    ("  =1 & SR permits",  "cr2rfi_permit"),
    ("autovec 0x5000ed08", "ed08_probe"),
    ("OP_IRQ reached",     "opirq_reached"),
    ("OP_IRQ (emul op40)", "op_irq_emul40"),
    ("OP_IRQ_NW jsr",      "opirq_nw_jsr"),
]

def fmt(v):
    return "-" if v is None else str(v)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--compare", action="store_true", help="side-by-side columns")
    a = ap.parse_args()
    parsed = [(p, parse(p)[0]) for p in a.logs]
    parsed = [(p, r) for p, r in parsed if r is not None]
    if not parsed:
        sys.exit(1)

    if a.compare or len(parsed) > 1:
        names = [p.split("/")[-1][:16] for p, _ in parsed]
        w = max(18, *(len(n) for n in names)) + 1
        print("S4 chain".ljust(22) + "".join(n.rjust(w) for n in names))
        print("-" * (22 + w * len(names)))
        for label, key in ROWS:
            print(label.ljust(22) + "".join(fmt(r[key]).rjust(w) for _, r in parsed))
        print()
        for p, r in parsed:
            stage, why = verdict(r)
            print(f"[{p.split('/')[-1]}] {stage}: {why}")
    else:
        p, r = parsed[0]
        print(f"=== S4 chain: {p} ===")
        for label, key in ROWS:
            print(f"  {label:22} {fmt(r[key])}")
        stage, why = verdict(r)
        print(f"\n  VERDICT: {stage}\n           {why}")

if __name__ == "__main__":
    main()
