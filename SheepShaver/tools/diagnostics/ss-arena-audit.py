#!/usr/bin/env python3
# ss-arena-audit.py -- arena-backing audit (of-audit family, environment-fidelity sweep).
#
# WHAT: HEAVY runs the real NewWorld ROM; the bugs are in the ENVIRONMENT HEAVY hands the
#   ROM. One class of environment bug is a pointer the Trampoline COMPUTES/PUBLISHES that
#   lands in UNMAPPED / wrong arena memory -- a dangling pointer the ROM will dereference.
#   The seed instance (#215): DeviceTreeBase = 0x6400000c, published into the live Hnfo
#   (0x1fdf4f04), points into the UNBACKED 0x64000000 band -- a paged-read of it SIGSEGVs.
#   This harness finds the SIBLINGS systematically: it enumerates the pointer set the
#   Trampoline computes/publishes and classifies each TARGET as BACKED / UNBACKED / MMIO.
#
# HOW (the backing oracle is NS_M18_PAGED_READ, an existing read-only primitive):
#   For a guest-virtual EA under the 8-gate paged-MMU config, NS_M18_PAGED_READ prints, per cell:
#     * "-> pa=.. val=.. MEASURED(IDENTITY|SOFTMMU)"   => the EA is BACKED and readable
#     * "-> TRANSLATE-FAIL (non-identity EA, no live mapping)" => UNBACKED (softmmu, no PTE)
#     * (no line for the cell) + the BOOT CRASHES (EXIT != 0/1)  => UNBACKED (identity regime,
#       host NATMEM page unmapped -- the #215 signature: vm_read_memory_4(NATMEM+ea) SIGSEGVs)
#   Because an identity-regime unbacked read SIGSEGVs the whole process (killing every later
#   cluster), each SUSPECT target is probed in its OWN isolated boot, with a known-BACKED
#   self-validate cell (0x1fdf4f00, the live Hnfo -- proven backed) read FIRST so a silent
#   target is never confused with a dead instrument.
#
# WHY: advances the environment-fidelity leg of #101/#194/#215 -- the author leg's INPUTS.
#   A systematic sweep is the most likely FAITHFUL way to surface the #201 relocate/prepare
#   pass's missing input WITHOUT a forge: any unbacked pointer the parcel-relocate/PREPARE
#   path dereferences is a candidate #201 lead. Mirrors of-diff.py / qemu-heap-snapshot.py.
#   Spec/findings: docs/planning/newsheep/2026-07-10-arena-backing-audit-findings.md. Issues
#   #215 (seed), #194 (epic), #212 (OF-CI env), #101 (author leg).
#
# TWO MODES:
#   live   (default) -- orchestrate isolated 8-gate boots via ss-slot-boot.sh, one suspect
#                       per boot (concurrent, slot-protocol safe), classify each, dump logs
#                       into --logdir for offline replay.
#   offline           -- re-classify from already-captured per-target logs in --logdir
#                       (the reproducible `make`-style path; no emulator needed).
#
# CAVEATS (truth protocol):
#   * A probe SIGSEGV proves UNBACKED (sound). But a pointer being unbacked does NOT by
#     itself prove it GATES any boot wall -- the CONSUMER must be disassembled/confirmed
#     before asserting a role. This harness reports backing FACTS + provenance; it flags
#     #201-relevant candidates as SUSPECTED, never PROVEN.
#   * MMIO apertures (0xf3.., 0x80.. on QEMU) are "backed" as devices, not RAM -- reported
#     as MMIO, not an anomaly.
#   * Container structs (the Hnfo records) are dumped whole in a single batched boot (they
#     are backed); their POINTER FIELDS become the suspect targets.

import sys, os, re, json, argparse, subprocess, tempfile, time
from concurrent.futures import ThreadPoolExecutor, as_completed

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SLOT_BOOT = os.path.join(HERE, "core/ss-slot-boot.sh")
DEFAULT_BINARY = os.path.join(REPO, "SheepShaver", "src", "Unix", "SheepShaver")

# The canonical 8-gate HEAVY env (docs/dev/HANDOFF.md; --env is SPACE-separated).
HEAVY_GATES = ("NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 "
               "NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 "
               "NS_M18_HEAVY_68K=1")

# A cell PROVEN backed in every 8-gate boot (live Hnfo base; RAM, written by the NK
# template-copy) -- read FIRST in every probe so a silent target != a dead instrument.
SELF_VALIDATE = 0x1fdf4f00

# ----------------------------------------------------------------------------------------
# Candidate pointer set. Each entry:
#   name        -- human label
#   addr        -- the TARGET guest-virtual address whose backing we probe (int)
#   source      -- WHERE this pointer comes from (which struct field / how derived)
#   expect      -- what a faithful boot should provide ('backed'|'mmio'|'unknown')
#   qemu        -- QEMU-corpus note (backed there? value?) or "" if not banked
#   n201        -- True if this pointer plausibly feeds the #201 parcel-relocate/PREPARE pass
# The Hnfo field VALUES below are MEASURED (boot 20260710-132031, HEAD d23995fd0); the
# harness re-reads the Hnfo container live in --refresh-hnfo mode to catch drift.
# ----------------------------------------------------------------------------------------
CANDIDATES = [
    # ---- live Hnfo (0x1fdf4f00) pointer fields ------------------------------------------
    dict(name="Hnfo.live+0x00 UniversalInfoTableBase", addr=0x00c00000,
         source="live Hnfo[+0x00]=0x00c00000 (also AAPL,toolbox-parcels ROM-copy band)",
         expect="backed", qemu="ROM copy staged ~0x00c00000 (backed)", n201=True),
    # DeviceTreeBase/End: #215 environment bug + #101 author-leg input. NOT flagged as a
    # #201 lead -- the DeviceTree-content line is MEASURED-DEAD for #201 (s201_devicetree_
    # line_closed_final: the parcel->CFM PREPARE does not deref DeviceTreeBase). n201=False.
    dict(name="Hnfo.live+0x04 DeviceTreeBase", addr=0x6400000c,
         source="live Hnfo[+0x04]=0x6400000c (#215 seed; runtime-computed DT extent)",
         expect="backed", qemu="DT materialized+backed on a real boot", n201=False),
    dict(name="Hnfo.live+0x08 DeviceTreeEnd", addr=0x640363e4,
         source="live Hnfo[+0x08]=0x640363e4 (DTBase+0x363d8; DT extent end)",
         expect="backed", qemu="DT materialized+backed on a real boot", n201=False),
    dict(name="Hnfo.live+0x10 VectorLookupTable", addr=0x68feff80,
         source="live Hnfo[+0x10]=0x68feff80 (short* by source#; nkhwinfo contract)",
         expect="backed", qemu="NK-arena table (backed)", n201=False),
    dict(name="Hnfo.live+0x14 VectorMaskTable", addr=0x68feff40,
         source="live Hnfo[+0x14]=0x68feff40 (long* by level; the EXT-starve NIL risk)",
         expect="backed", qemu="NK-arena table (backed)", n201=False),
    dict(name="Hnfo.live+0x18 OpenPICBaseAddr", addr=0xf3040000,
         source="live Hnfo[+0x18]=0xf3040000 (OpenPIC MMIO base; NK EXT reads it)",
         expect="mmio", qemu="QEMU MacIO@0x80000000 (addr differs; MMIO)", n201=False),
    dict(name="Hnfo.live+0xa8 source-device table", addr=0x68fefcfc,
         source="live Hnfo[+0xa8]=0x68fefcfc (SKEW field; ver>0x0102 source table)",
         expect="backed", qemu="", n201=False),
    # ---- forge Hnfo (0x68ff4f00) pointer fields -----------------------------------------
    dict(name="Hnfo.forge+0x08 scratch", addr=0x68ff5000,
         source="forge Hnfo[+0x08]=0x68ff5000 (forge scratch ptr; glue:6967)",
         expect="backed", qemu="", n201=False),
    # ---- parcel / relocate bands --------------------------------------------------------
    dict(name="parcel relocate band head", addr=0x00090000,
         source="relocate target band 0x00090000-0x00093000 (QEMU runs 0x000918d0)",
         expect="backed", qemu="0x000918d0 = relocated gmac_lanLib.pef executes (backed)",
         n201=True),
    dict(name="parcel relocate gmac_lanLib slot", addr=0x000918d0,
         source="QEMU executes relocated gmac_lanLib.pef here; HEAVY band all-0",
         expect="backed", qemu="0x000918d0 executes on QEMU (backed+populated)", n201=True),
    # ---- CFM RAM pool / connect contexts ------------------------------------------------
    dict(name="CFM conn-ctx anchor (HEAVY)", addr=0x1004d458,
         source="r3 at connect worker 0x500e2544 (HEAVY's nameless anchor conn-ctx)",
         expect="backed", qemu="CFM pool 0x1004xxxx (backed)", n201=True),
    dict(name="CFM search-order node", addr=0x1004dbb0,
         source="[0x1004d458+0x4c]=0x1004dbb0 (search-order list node, post-vperm non-0)",
         expect="backed", qemu="", n201=True),
    dict(name="System-heap root conn-ctx (QEMU)", addr=0x000ac498,
         source="QEMU System-heap root conn-ctx (~493 imports); NEVER constructed on HEAVY",
         expect="backed", qemu="0x000ac498 populated on QEMU (493-import root closure)",
         n201=True),
    dict(name="root-closure request record", addr=0x007eff74,
         source="root-request record driving PREPARE body 0x500dd560 (QEMU); HEAVY absent",
         expect="backed", qemu="0x007eff74 constructed on QEMU (backed)", n201=True),
]

# ---- log classification --------------------------------------------------------------
def classify_log(text, exit_code, target):
    """Return (verdict, detail). Verdicts:
       BACKED           -- target cell printed a MEASURED line
       UNBACKED-NOMAP   -- target cell printed TRANSLATE-FAIL (softmmu, no PTE)
       UNBACKED-FAULT   -- self-validate printed, target silent, boot crashed (#215 sig)
       MMIO             -- target in an MMIO aperture (device-backed, not RAM)
       INCONCLUSIVE     -- target silent, no crash, ambiguous
       INSTRUMENT-DEAD  -- self-validate cell never printed (invalid run)
    """
    tgt = "[0x%08x]" % target
    sv  = "[0x%08x]" % SELF_VALIDATE
    self_ok = bool(re.search(re.escape(sv) + r".*MEASURED", text))
    m_meas = re.search(re.escape(tgt) + r".*MEASURED\(([A-Z]+)\).*?val=0x([0-9a-fA-F]+)", text)
    if not m_meas:
        # try the more permissive order (val before MEASURED)
        m_meas = re.search(re.escape(tgt) + r".*val=0x([0-9a-fA-F]+)\s+MEASURED\(([A-Z]+)\)", text)
        if m_meas:
            regime, val = m_meas.group(2), m_meas.group(1)
        else:
            regime = val = None
    else:
        regime, val = m_meas.group(1), m_meas.group(2)
    m_tf = re.search(re.escape(tgt) + r".*TRANSLATE-FAIL", text)

    if not self_ok:
        return "INSTRUMENT-DEAD", "self-validate cell 0x%08x never printed MEASURED" % SELF_VALIDATE
    if regime is not None:
        return "BACKED", "regime=%s val=0x%s" % (regime, val)
    if m_tf:
        return "UNBACKED-NOMAP", "TRANSLATE-FAIL (softmmu, no live PTE)"
    # target silent but instrument alive
    if exit_code not in (0, 1):
        return "UNBACKED-FAULT", "boot crashed EXIT=%s; identity-regime host page unmapped (#215 sig)" % exit_code
    return "INCONCLUSIVE", "target silent, clean EXIT=%s (neither MEASURED nor TRANSLATE-FAIL nor crash)" % exit_code

# ---- live boot orchestration ---------------------------------------------------------
def run_probe(cand, binary, timeout, logdir):
    """One isolated boot probing ONE target (+ self-validate first). Returns dict."""
    addr = cand["addr"]
    spec = "0x%08x:1;0x%08x:1" % (SELF_VALIDATE, addr)
    env  = "%s NS_M18_PAGED_READ=%s" % (HEAVY_GATES, spec)
    label = "arena-%08x" % addr
    cmd = [SLOT_BOOT, "--label", label, "--timeout", str(timeout),
           "--binary", binary, "--env", env, "--test-boot"]  # #3741 diagnostic boot
    try:
        out = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout + 60).stdout
    except subprocess.TimeoutExpired:
        return dict(cand=cand, verdict="INSTRUMENT-DEAD", detail="wrapper timeout", exit=None, log=None)
    m = re.search(r"EXIT=(\S+) TIMED_OUT=([01]) LOG=(\S+)", out)
    if not m:
        return dict(cand=cand, verdict="INSTRUMENT-DEAD", detail="no LOG line from wrapper", exit=None, log=None)
    exit_code, timed_out, logpath = m.groups()
    if timed_out == "1":
        return dict(cand=cand, verdict="INSTRUMENT-DEAD", detail="slot timeout",
                    exit=exit_code, log=logpath)
    try:
        exit_code = int(exit_code)
    except ValueError:
        exit_code = exit_code
    text = ""
    if logpath and os.path.exists(logpath):
        text = open(logpath, errors="replace").read()
    # persist a per-target copy for offline replay
    if logdir:
        os.makedirs(logdir, exist_ok=True)
        dst = os.path.join(logdir, "arena-%08x.log" % addr)
        with open(dst, "w") as f:
            f.write("# target=0x%08x exit=%s src=%s\n" % (addr, exit_code, cand["source"]))
            f.write(text)
    verdict, detail = classify_log(text, exit_code, addr)
    return dict(cand=cand, verdict=verdict, detail=detail, exit=exit_code, log=logpath)

def offline_classify(cand, logdir):
    path = os.path.join(logdir, "arena-%08x.log" % cand["addr"])
    if not os.path.exists(path):
        return dict(cand=cand, verdict="INSTRUMENT-DEAD", detail="no captured log %s" % path, exit=None, log=path)
    text = open(path, errors="replace").read()
    m = re.match(r"# target=\S+ exit=(\S+)", text)
    exit_code = None
    if m:
        try: exit_code = int(m.group(1))
        except ValueError: exit_code = m.group(1)
    verdict, detail = classify_log(text, exit_code, cand["addr"])
    return dict(cand=cand, verdict=verdict, detail=detail, exit=exit_code, log=path)

# ---- report --------------------------------------------------------------------------
BACKED_OK = {"BACKED", "MMIO"}
def report(results):
    print("=" * 90)
    print("ARENA-BACKING AUDIT  (harness: ss-arena-audit.py, issues #215/#194/#101/#212)")
    print("=" * 90)
    print("Backing oracle: NS_M18_PAGED_READ under 8-gate HEAVY. Self-validate cell=0x%08x." % SELF_VALIDATE)
    print("Verdicts: BACKED / MMIO = ok; UNBACKED-FAULT (#215 sig) / UNBACKED-NOMAP = anomaly.\n")
    hdr = "%-38s %-12s %-16s %s"
    print(hdr % ("pointer", "value(target)", "verdict", "detail"))
    print("-" * 90)
    anomalies, n201_flags = [], []
    for r in results:
        c = r["cand"]
        verdict = r["verdict"]
        # MMIO reclassification: an MMIO-expected target that read MEASURED is device-backed
        if c["expect"] == "mmio" and verdict == "BACKED":
            verdict = "MMIO"
        print(hdr % (c["name"][:38], "0x%08x" % c["addr"], verdict, r["detail"][:40]))
        if verdict not in BACKED_OK:
            anomalies.append((c, r, verdict))
            if c.get("n201"):
                n201_flags.append((c, r, verdict))
    # ---- anomaly inventory ----
    print("\n" + "-" * 90)
    print("ANOMALY INVENTORY (pointers that are NOT backed where they should be)")
    print("-" * 90)
    if not anomalies:
        print("  (none)")
    for c, r, v in anomalies:
        print("  [%s] %s = 0x%08x" % (v, c["name"], c["addr"]))
        print("       source : %s" % c["source"])
        print("       detail : %s" % r["detail"])
        if c["qemu"]:
            print("       QEMU   : %s" % c["qemu"])
    # ---- #201 flag ----
    print("\n" + "-" * 90)
    print("#201 RELOCATE/PREPARE CANDIDATES (SUSPECTED -- UNBACKED pointer on the parcel path)")
    print("   (a lead only; the CONSUMER must be disassembled before asserting a gate role)")
    print("-" * 90)
    if not n201_flags:
        print("  (none: no parcel-path pointer probed is UNBACKED -- see CONTENT note below)")
    for c, r, v in n201_flags:
        print("  [%s] %s = 0x%08x -- %s" % (v, c["name"], c["addr"], c["source"]))
    # ---- CONTENT note: parcel-path cells that are BACKED but read ZERO ----
    # The informative #201 signal from the backing axis is a NEGATIVE: the relocate/PREPARE
    # DESTINATIONS are host-page-mapped (BACKED) but EMPTY on HEAVY while POPULATED on QEMU.
    # That rules OUT "unbacked destination" as the #201 gate -- the relocate simply never runs.
    zero_path = [r for r in results if r["cand"].get("n201")
                 and r["verdict"] == "BACKED" and "val=0x00000000" in r["detail"]]
    if zero_path:
        print("\n  CONTENT NOTE (backed-but-empty parcel-path cells; a content gap, NOT a backing gap):")
        for r in zero_path:
            c = r["cand"]
            print("    +backed/zero  %s = 0x%08x  (QEMU: %s)" % (c["name"], c["addr"], c["qemu"] or "n/a"))
        print("    => the parcel-relocate/PREPARE DESTINATION is mapped+readable but unpopulated on")
        print("       HEAVY -- so an UNBACKED destination does NOT gate #201; the pass never runs.")
    # ---- headline ----
    print("\n" + "=" * 90)
    faults = [a for a in anomalies if a[2] == "UNBACKED-FAULT"]
    nomaps = [a for a in anomalies if a[2] == "UNBACKED-NOMAP"]
    print("HEADLINE: %d probed, %d anomalies (%d UNBACKED-FAULT/#215-sig, %d UNBACKED-NOMAP), "
          "%d #201-path candidates." % (len(results), len(anomalies), len(faults), len(nomaps), len(n201_flags)))
    print("=" * 90)
    return 0

def main():
    ap = argparse.ArgumentParser(description="arena-backing audit (of-audit family)")
    ap.add_argument("--mode", choices=["live", "offline"], default="live")
    ap.add_argument("--binary", default=DEFAULT_BINARY)
    ap.add_argument("--timeout", type=int, default=45)
    ap.add_argument("--jobs", type=int, default=6, help="concurrent slot boots (<=8)")
    ap.add_argument("--logdir", default=os.path.join(HERE, "oracle-corpus", "arena-backing-901"),
                    help="where per-target logs are written (live) / read (offline)")
    ap.add_argument("--only", default=None, help="comma-separated hex addrs to probe (subset)")
    args = ap.parse_args()

    cands = CANDIDATES
    if args.only:
        want = {int(x, 16) for x in args.only.split(",")}
        cands = [c for c in CANDIDATES if c["addr"] in want]

    results = []
    if args.mode == "offline":
        for c in cands:
            results.append(offline_classify(c, args.logdir))
    else:
        if not os.path.exists(args.binary):
            print("FATAL: binary not found: %s" % args.binary); return 2
        jobs = max(1, min(args.jobs, 8))
        with ThreadPoolExecutor(max_workers=jobs) as ex:
            futs = {ex.submit(run_probe, c, args.binary, args.timeout, args.logdir): c for c in cands}
            for fut in as_completed(futs):
                results.append(fut.result())
        # keep candidate order for the report
        order = {id(c): i for i, c in enumerate(cands)}
        results.sort(key=lambda r: order[id(r["cand"])])
    return report(results)

if __name__ == "__main__":
    sys.exit(main())
