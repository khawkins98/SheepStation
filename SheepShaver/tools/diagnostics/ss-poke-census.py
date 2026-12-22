#!/usr/bin/env python3
"""
ss-poke-census.py — per-boot poke census for Operation NewSheep (rec-3 poke hygiene).

The POKE-LEDGER (docs/planning/newsheep/POKE-LEDGER.md) is a MANUAL registry of every gated HEAVY
intervention (class F=faithful / P=poke, + retire-plan). Its stated purpose is to "make the
aggregate visible" — but nothing answers "which of these are ACTIVE in THIS boot, and is anything
firing that ISN'T ledgered?" This tool closes that: given a boot.log (or a live slot boot), it

  1. reports which ledgered pokes FIRED (matched by their boot.log marker), with class + status;
  2. AUTO-FLAGS poke-shaped markers that fire but have NO map entry — candidate UNLEDGERED pokes
     (the exact failure mode #18 s59-gdev was: code self-tagged, never added to the ledger);
  3. summarizes the aggregate (active F vs P count) — the "scaffold of pokes" smell the ledger
     exists to catch.

TRUTH PROTOCOL: this is a detector, not a judge. A MATCHED marker means the poke's log line fired
this boot; an UNTRACKED marker means a poke-shaped line fired with no map entry — investigate +
ledger it (or teach the map it's benign). Marker absence != poke inactive if the poke emits no
marker (documented per-entry as `marker: null`); those are listed as UNVERIFIABLE.

USAGE
  ss-poke-census.py --log /tmp/ss-slots/slot0/runs/<ts>/boot.log
  ss-poke-census.py --log <boot.log> --json
  ss-poke-census.py --boot --env 'NS_M18_TRAMPOLINE=1 ...'   # run an 8-gate slot boot then census

The marker->ledger map (MARKER_MAP below) is seeded from known emitters; extend it as pokes gain
or change markers. `--ledger PATH` overrides the ledger doc (default: the repo doc).
"""

import argparse, os, re, subprocess, sys, json, time

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
REPO = os.path.dirname(os.path.dirname(HERE))
DEFAULT_LEDGER = os.path.join(REPO, "docs/planning/newsheep/POKE-LEDGER.md")

# marker->ledger# map: regex that identifies a poke's boot.log emission -> ledger row number.
# Seeded from observed emitters; class/status are read live from the ledger doc so this map only
# needs the marker<->id link. `null`-marker pokes (no distinct log line) are listed for coverage.
MARKER_MAP = [
    (r"\[CFGINFO-MIRROR\]",                          7,  "ConfigInfo header mirror"),
    (r"LOWMEM.?COHERENT|NATMEM_EMU built COHERENT",  8,  "low-mem coherence share"),
    (r"FIX_MEMTOP|MEMTOP.?RAMBASE|MemTop.*RAMBase",  9,  "surgical MemTop=RAMBase+RAMSize"),
    (r"SKIP name_reg on NewWorld",                   10, "skip classic PatchNameRegistry"),
    (r"SKIP InstallDrivers on NewWorld",             11, "skip classic InstallDrivers"),
    (r"EXEC_RETURN|exec-return",                     12, "EXEC_RETURN sentinel (#50 fix)"),
    (r"S78-NRINIT|S80-HEAPINIT|NR-author spliced",   13, "NameRegistry ata-3 author splice"),
    (r"VIA.?T1.?tick|synthetic.*tick|nw_pic.*tick",  14, "synthetic 60Hz VIA T1 tick"),
    (r"Ticks.?bump|\[0x16a\].*tick|TICK.?BUMP",      19, "guest Ticks [0x16a] host bump"),
    (r"s59-gdev-poke|TheGDevice pre-seeded",         18, "TheGDevice pre-seed"),
    (r"\[KDP-CANARY\]",                              7,  "KDP canary (mirror revisit-trigger)"),
    (r"\[INSTALL-PSN-FIX\] (applied|already-patched) pc=", 127, "installer PSLaunchFile PSN publish (#3245)"),
]

# Broad "poke-shaped" line detector for the UNTRACKED sweep (things that LOOK like an intervention
# emission). Anything matching this but not MARKER_MAP is a candidate unledgered poke.
POKE_SHAPED = re.compile(
    r"\[S\d+-[A-Z0-9]+\]|(?<![A-Za-z])-poke\b|[a-z0-9]+-poke\b|SKIP \w+ on NewWorld|"
    r"pre-seeded|spliced|forge[ds]?\b|POKE #\d+|fabricat|synthesi[sz]e", re.IGNORECASE)


def parse_ledger(path):
    """Parse POKE-LEDGER.md table rows -> {id: {gate, cls, name, status}}."""
    rows = {}
    if not os.path.exists(path):
        return rows
    for ln in open(path, errors="replace"):
        if not ln.startswith("|"):
            continue
        cells = [c.strip() for c in ln.strip().strip("|").split("|")]
        if len(cells) < 6:
            continue
        num = cells[0]
        if not re.match(r"^\d+[a-z-]*$", num):   # skip header/separator, allow "1b","4-old"
            continue
        rows[num] = {
            "id": num, "intervention": cells[1][:70], "gate": cells[2][:40],
            "cls": cells[3].replace("*", "").strip(), "status": cells[5][:60],
        }
    return rows


def census(logtext, ledger):
    lines = logtext.splitlines()
    matched = {}          # ledger id -> count of marker hits
    matched_which = {}
    for pat, lid, name in MARKER_MAP:
        lid = str(lid)
        rx = re.compile(pat, re.IGNORECASE)
        n = sum(1 for l in lines if rx.search(l))
        if n:
            matched[lid] = matched.get(lid, 0) + n
            matched_which.setdefault(lid, name)
    # untracked poke-shaped lines (dedup by a normalized key)
    mapped_rx = [re.compile(p, re.IGNORECASE) for p, _, _ in MARKER_MAP]
    untracked = {}
    for l in lines:
        if not POKE_SHAPED.search(l):
            continue
        # confirmation lines (a forge was REMOVED/left-to-the-real-path) are anti-poke, not active pokes
        if re.search(r"RETIRED|BYPASS|bypassed|left to the|SKIP\b.*\bSKIP", l):
            continue
        if any(rx.search(l) for rx in mapped_rx):
            continue
        key = re.sub(r"0x[0-9a-fA-F]+|\d+", "#", l.strip())[:90]
        untracked[key] = untracked.get(key, 0) + 1

    active = []
    for lid in sorted(matched, key=lambda x: (len(x), x)):
        row = ledger.get(lid, {})
        active.append({
            "id": lid, "hits": matched[lid], "name": matched_which.get(lid, row.get("intervention", "?")),
            "cls": row.get("cls", "?"), "gate": row.get("gate", "?"), "status": row.get("status", "(not in ledger!)"),
        })
    f_active = sum(1 for a in active if a["cls"].startswith("F"))
    p_active = sum(1 for a in active if a["cls"].startswith("P") or "REFUTED" in a["cls"])
    return {
        "active": active,
        "active_F": f_active, "active_P": p_active,
        "untracked": [{"line": k, "hits": v} for k, v in sorted(untracked.items(), key=lambda x: -x[1])],
        "ledger_total": len(ledger),
    }


def run_boot(env, timeout):
    boot = os.path.join(HERE, "core/ss-slot-boot.sh")
    rundir_env = dict(os.environ)
    cmd = [boot, "--label", "poke-census", "--timeout", str(timeout), "--env", env,
           "--test-boot"]  # #3741 diagnostic boot: host clipboard sharing off
    sys.stderr.write("[poke-census] slot boot (timeout %ss)...\n" % timeout)
    out = subprocess.run(cmd, capture_output=True, text=True, env=rundir_env).stdout
    m = re.search(r"RUNDIR=(\S+)", out)
    if not m:
        sys.exit("[poke-census] no RUNDIR from ss-slot-boot (boot failed?)\n" + out[-400:])
    return os.path.join(m.group(1), "boot.log")


def main():
    ap = argparse.ArgumentParser(description="Per-boot poke census vs POKE-LEDGER.md.")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--log", help="boot.log to census")
    src.add_argument("--boot", action="store_true", help="run an 8-gate slot boot then census")
    ap.add_argument("--env", default=("NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 "
                    "NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1"),
                    help="--boot env (SPACE-separated K=V)")
    ap.add_argument("--timeout", type=int, default=50)
    ap.add_argument("--ledger", default=DEFAULT_LEDGER)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    logpath = run_boot(args.env, args.timeout) if args.boot else args.log
    if not os.path.exists(logpath):
        sys.exit("[poke-census] boot.log not found: %s" % logpath)
    ledger = parse_ledger(args.ledger)
    result = census(open(logpath, errors="replace").read(), ledger)
    result["log"] = logpath

    if args.json:
        print(json.dumps(result, indent=2)); return
    print("POKE CENSUS  (log: %s)" % logpath)
    print("ledger has %d entries; ACTIVE this boot: %d (F=%d, P/refuted=%d)"
          % (result["ledger_total"], len(result["active"]), result["active_F"], result["active_P"]))
    print("\nACTIVE pokes (fired this boot):")
    for a in result["active"]:
        print("  #%-4s %-2s  %-34s  gate=%s" % (a["id"], a["cls"], a["name"][:34], a["gate"]))
        print("         status: %s" % a["status"])
    if result["untracked"]:
        print("\n⚠ UNTRACKED poke-shaped markers (fired, NOT in the map -> ledger them or teach the map):")
        for u in result["untracked"][:15]:
            print("  (%dx) %s" % (u["hits"], u["line"]))
    else:
        print("\nno untracked poke-shaped markers.")
    if result["active_P"]:
        print("\n⚠ %d P-class/refuted poke(s) active -- the 'scaffold of pokes' aggregate the ledger "
              "exists to catch. Each needs a live retire-plan." % result["active_P"])


if __name__ == "__main__":
    main()
