#!/usr/bin/env python3
"""
reg-traj.py — FORWARD registration-trajectory capture for #101 (Operation NewSheep, WS-A).

Folds a QEMU-oracle memory-watch trajectory (from qemu-memwatch-traj-plugin.c, addrs= mode)
over the CFM locator-registry / "store S" region into the FROZEN ordered-event schema:

    {"seq": <int>, "kind": "register|connect|prepare", "cell": "0x...", "value": "0x...",
     "frag_name": "<ascii or null>", "pc_virt": "0x...", "pc_ss": "0x..."}

The plate-order plan (docs/archive/2026-07/2026-07-02-s101-forward-plate-order-plan.md) treats
each coupled precondition on the healthy boot as a CFM register/connect/prepare event = a store
into the locator-registry the resolver walks. Watch that region forward -> the ordered events =
the dependency graph; diff vs HEAVY (WS-C) -> the missing plate-SET.

WHAT THIS TOOL DOES (and does NOT):
  - CLASSIFY each observed store into a `kind` by its target cell (a cell map; --cell-map plugs in
    WS-B's PINNED-INTERFACE-#2 map; a documented default is used until B lands).
  - DECODE `frag_name` from the fragment record when the cell map gives a name-offset AND the name
    bytes are captured (see LIMITATION below); null otherwise. Truth-protocol: a name we did not
    OBSERVE is null, never fabricated.
  - REBASE the writer PC virt->SS: ROM 0xffcXXXXX <-> SS 0x500XXXXX (delta 0xafc00000); System-RAM /
    arena (0x0xxxxxxx, 0x68xxxxxx) addresses are identical on both rigs (pc_ss == pc_virt there).
  - POSITIVE CONTROL: the capture MUST reproduce the known $ABE9-install event
    ([0x1da4] -> 0x000c677c, ~0.7s in). We self-check and mark the whole capture UNTRUSTED if absent.

  - It does NOT follow pointers. "Store S" is reached via *(*(0x10053510))+0x24 then a +0x1c linked
    list -- a pointer chain whose live addresses are only known at runtime. The in-band QEMU plugin
    watches a FIXED cell/range set, so this tool delivers the FIXED-CELL version: it watches the
    anchor cells we CAN name statically (0x10053510 and the $ABE9 trap slot [0x1da4]) plus any
    concrete cells/ranges WS-B pins. Following the live list needs either (a) a two-pass capture
    (read the head pointer via the QEMU monitor, then re-arm addrs= at the resolved node addresses)
    or (b) a plugin that dereferences in the mem_cb -- both are follow-ups, noted in README-regtraj.md.

TWO MODES:
  --fold LOG   : fold an existing qemu.log that already has [MEMWATCH-TRAJ] lines (no boot).
  --boot       : drive qemu-rig.sh with the traj plugin over the watch-list, then fold. Reaps QEMU.

USAGE
  # Fold an existing capture:
  reg-traj.py --fold /tmp/qemu-oracle/qemu.log --json

  # Capture fresh over the default store-S watch-list (drives qemu-rig.sh, reaps):
  reg-traj.py --boot --timeout 75 --json --out /tmp/reg-traj.jsonl

  # Plug in WS-B's cell map + watch-list:
  reg-traj.py --boot --cell-map docs/planning/newsheep/store-s-cell-map.json \\
      --watch 0x1da4,0x10053510,0x100538d0:0x100538ff --json
"""

import argparse, json, os, re, subprocess, sys, time, glob

# ---------------------------------------------------------------------------
# Address rebasing.  ROM: SS 0x50000000 base <-> QEMU virt 0xffc00000 base.
ROM_SS_BASE   = 0x50000000
ROM_VIRT_BASE = 0xffc00000
ROM_DELTA     = ROM_VIRT_BASE - ROM_SS_BASE          # 0xafc00000
ROM_VIRT_LO, ROM_VIRT_HI = 0xffc00000, 0xffffffff

def pc_virt_to_ss(pc_virt):
    """Map a QEMU guest-virtual writer PC to the shared SS address space.
    ROM (0xffcXXXXX) rebases by -0xafc00000; everything else (System-RAM 0x0xxxxxxx,
    arena 0x68xxxxxx) is identity (same VA on both rigs)."""
    if ROM_VIRT_LO <= pc_virt <= ROM_VIRT_HI:
        return pc_virt - ROM_DELTA
    return pc_virt

# ---------------------------------------------------------------------------
# The FROZEN positive control: the $ABE9 NameRegistry-trap install.
# [0x1da4] (68k low-mem trap slot for $ABE9) receives the installed RoutineDescriptor
# address 0x000c677c ~0.7s into a healthy 9.0.1/9.2.1 QEMU boot.  If this transition is
# absent from a capture, the capture is UNTRUSTED (the watch-list or boot failed).
POS_CONTROL_CELL  = 0x1da4
POS_CONTROL_VALUE = 0x000c677c

# ---------------------------------------------------------------------------
# DEFAULT cell map (PINNED INTERFACE #2 placeholder until WS-B lands
# docs/planning/newsheep/2026-07-02-store-s-cell-map.md as JSON).
#
# Each entry: a cell (or lo:hi range) -> {kind, name (static label), name_off (offset into the
# fragment record where the packed name lives, for frag_name decode when captured)}.
# `kind` classifies the store: register (a locator-registry entry / list-node write),
# connect (a connection/import binding), prepare (a prepared-PEF body pointer / installed RD).
#
# These are the STATICALLY-nameable anchors from the plate-order plan + CLAUDE.md store-S notes.
# The live +0x1c locator list and record+8 body pointers are pointer-followed (see LIMITATION) and
# are supplied by WS-B's map or a --watch range once their concrete addresses are known.
DEFAULT_CELL_MAP = {
    # $ABE9 trap slot -- the install is the terminal "prepare" (installed RoutineDescriptor).
    "0x1da4":      {"kind": "prepare", "name": "$ABE9-NameRegistry-trap"},
    # CFM store-S root anchor: *(0x10053510) -> store base; +0x24 = locator-registry head.
    "0x10053510":  {"kind": "register", "name": "cfm-store-S-root"},
    # System CFM search-order locator-registry head cell (CLAUDE.md NS_M18_CFMREG_DUMP anchor).
    "0x100538d0":  {"kind": "register", "name": "cfm-searchorder-head"},
}

def load_cell_map(path):
    """Load WS-B's cell map (JSON: {cell_or_range: {kind, name, name_off}}) or fall back to default."""
    if not path:
        return dict(DEFAULT_CELL_MAP), "built-in default (WS-B map not supplied)"
    with open(path) as f:
        data = json.load(f)
    # Accept either a flat {cell: {...}} object or {"cells": {...}} wrapper.
    cells = data.get("cells", data)
    return cells, path

def _norm_addr(s):
    return int(s, 16) if isinstance(s, str) else int(s)

def build_classifier(cell_map):
    """Return a fn(addr)->(kind, name, name_off, unmapped) using the cell map. A cell not in the map
    is classified 'register' by default (a store into the watched registry region we could not name)
    -- but flagged unmapped=True so the caller can surface it."""
    singles = {}
    ranges = []
    for key, meta in cell_map.items():
        kind = meta.get("kind", "register")
        name = meta.get("name")
        name_off = meta.get("name_off")
        if ":" in str(key):
            lo, hi = str(key).split(":")
            ranges.append((_norm_addr(lo), _norm_addr(hi), kind, name, name_off))
        else:
            singles[_norm_addr(key)] = (kind, name, name_off)
    def classify(addr):
        if addr in singles:
            k, n, off = singles[addr]
            return k, n, off, False
        for lo, hi, k, n, off in ranges:
            if lo <= addr <= hi:
                return k, n, off, False
        return "register", None, None, True
    return classify

# ---------------------------------------------------------------------------
# [MEMWATCH-TRAJ] seq=N st|ld addr=0xAAAAAAAA old=0x.../? new=0xNNNNNNNN pc=0xPPPPPPPP sz=S [nochange] [r24=..]
TRAJ_RE = re.compile(
    r"\[MEMWATCH-TRAJ\]\s+seq=(\d+)\s+(st|ld)\s+addr=0x([0-9a-fA-F]+)"
    r"\s+old=(\?|0x[0-9a-fA-F]+)\s+new=0x([0-9a-fA-F]+)"
    r"\s+pc=0x([0-9a-fA-F]+)\s+sz=(\d+)")

def parse_traj(paths):
    """Parse [MEMWATCH-TRAJ] lines into raw dicts in capture (seq) order. Stores only; loads
    (access=r) are informational for initial values and dropped from the event stream."""
    rows = []
    for path in paths:
        with open(path, errors="replace") as f:
            for ln in f:
                m = TRAJ_RE.search(ln)
                if not m:
                    continue
                if m.group(2) != "st":
                    continue
                rows.append({
                    "raw_seq": int(m.group(1)),
                    "addr": int(m.group(3), 16),
                    "old": None if m.group(4) == "?" else int(m.group(4), 16),
                    "new": int(m.group(5), 16),
                    "pc": int(m.group(6), 16),
                    "sz": int(m.group(7)),
                })
    return rows

def fold_events(rows, classify):
    """Classify + rebase raw stores into the ordered event schema. Re-assigns a dense monotonic
    seq (0..) in capture order so the event list IS the trajectory."""
    events = []
    unmapped = []
    for i, r in enumerate(rows):
        kind, name, name_off, is_unmapped = classify(r["addr"])
        # frag_name: we only emit a name we actually have evidence for. The static map `name` is a
        # LABEL of the cell, not the decoded fragment name; a true frag_name decode needs the record
        # bytes at name_off, which the fixed-cell capture does not read (pointer-follow LIMITATION).
        # So frag_name stays null unless a future pointer-following capture supplies the bytes.
        frag_name = None
        ev = {
            "seq": i,
            "kind": kind,
            "cell": "0x%08x" % r["addr"],
            "value": "0x%08x" % r["new"],
            "frag_name": frag_name,
            "pc_virt": "0x%08x" % r["pc"],
            "pc_ss": "0x%08x" % pc_virt_to_ss(r["pc"]),
            # non-schema provenance (kept out of the frozen 7 keys, prefixed _):
            "_cell_label": name,
            "_old": None if r["old"] is None else "0x%08x" % r["old"],
            "_unmapped": is_unmapped,
        }
        events.append(ev)
        if is_unmapped:
            unmapped.append(ev)
    return events, unmapped

def check_positive_control(rows):
    """Return (reproduced, detail). Reproduced iff a store to POS_CONTROL_CELL with new==POS_CONTROL_VALUE
    was observed. Also report the case where the cell was written but to a different value (partial)."""
    hits_cell = [r for r in rows if r["addr"] == POS_CONTROL_CELL]
    exact = [r for r in hits_cell if r["new"] == POS_CONTROL_VALUE]
    if exact:
        return True, "[0x%04x] -> 0x%08x observed (raw_seq %s)" % (
            POS_CONTROL_CELL, POS_CONTROL_VALUE, ",".join(str(r["raw_seq"]) for r in exact))
    if hits_cell:
        vals = ",".join("0x%08x" % r["new"] for r in hits_cell)
        return False, ("[0x%04x] WAS written (values: %s) but never to the expected 0x%08x -- "
                       "PARTIAL; watch-list correct, boot may have diverged" %
                       (POS_CONTROL_CELL, vals, POS_CONTROL_VALUE))
    return False, ("[0x%04x] NEVER written -- was it in the watch-list? add addr=0x1da4. "
                   "Capture is UNTRUSTED." % POS_CONTROL_CELL)

# ---------------------------------------------------------------------------
def default_watch_list(cell_map):
    """Derive the addrs= watch-list from the cell map keys, ALWAYS including the positive-control cell."""
    keys = list(cell_map.keys())
    if not any(_norm_addr(str(k).split(":")[0]) == POS_CONTROL_CELL for k in keys):
        keys.insert(0, "0x1da4")
    # normalize to plugin addrs= tokens (0xLO or 0xLO:0xHI)
    return ",".join(str(k) for k in keys)

def run_boot(watch_list, plugin, timeout, rundir):
    """Drive qemu-rig.sh with the traj plugin (addrs= watch-list), poll for stores, reap QEMU."""
    here = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    rig = os.path.join(here, "qemu_oracle/qemu-rig.sh")
    if not os.path.exists(plugin):
        sys.exit("traj plugin not found: %s (build: see qemu-memwatch-traj-plugin.c header)" % plugin)
    if not rundir:
        rundir = "/tmp/reg-traj-%s" % time.strftime("%Y%m%dT%H%M%S")
    # QEMU splits -plugin args on commas BEFORE the plugin sees them, so a single
    # addrs=A,B,C list is mis-parsed (only A survives; B,C become bogus boolean opts).
    # The plugin ACCUMULATES repeated addr= args (qemu_plugin_install loops argv), and each
    # addr=X survives QEMU's comma-split as its own argv entry. So emit the repeated form.
    # (Fix 2026-07-02: multi-cell watch was silently watching only the first address.)
    addr_args = ",".join("addr=%s" % a.strip() for a in watch_list.split(",") if a.strip())
    plugin_arg = "-plugin %s,%s,access=w,max=500000" % (plugin, addr_args)
    env = dict(os.environ, QEMU_EXTRA_ARGS="%s -d plugin" % plugin_arg)
    cmd = [rig, "--rundir", rundir, "--timeout", str(timeout), "--ladder", "70"]
    sys.stderr.write("[reg-traj] launching QEMU rig (timeout %ss); watch-list=%s\n" % (timeout, watch_list))
    subprocess.run(cmd, env=env, capture_output=True, text=True)
    qlog = os.path.join(rundir, "qemu.log")
    # qemu-rig.sh backgrounds QEMU; poll [MEMWATCH-TRAJ] count until stable, then reap.
    waited, stable, last = 0, 0, -1
    poll = 3
    while waited < timeout:
        time.sleep(poll); waited += poll
        try:
            # Count only STORE lines ("seq="), NOT the "[MEMWATCH-TRAJ] install:" banner.
            # (Fix 2026-07-02: the banner counts as instant activity and triggered a
            # premature stable-break / reap at ~9s before any real store was captured.)
            n = sum(1 for ln in open(qlog, errors="replace") if "[MEMWATCH-TRAJ] seq=" in ln)
        except OSError:
            n = 0
        if n > 0 and n == last:
            stable += 1
            if stable >= 2:
                break
        else:
            stable = 0
        last = n
    sys.stderr.write("[reg-traj] boot ran ~%ds; %d [MEMWATCH-TRAJ] lines so far\n" % (waited, max(last, 0)))
    pidf = os.path.join(rundir, "qemu.pid")
    if os.path.exists(pidf):
        try:
            qpid = int(open(pidf).read().strip())
            subprocess.run(["kill", str(qpid)], capture_output=True)
            sys.stderr.write("[reg-traj] reaped QEMU PID %d\n" % qpid)
        except (ValueError, OSError):
            pass
    if not os.path.exists(qlog):
        sys.exit("[reg-traj] rig produced no qemu.log at %s" % qlog)
    return qlog

# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description="Forward CFM registration-trajectory capture (#101 WS-A).")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--fold", metavar="QEMU_LOG", help="fold an existing qemu.log (accepts a glob)")
    mode.add_argument("--boot", action="store_true", help="drive qemu-rig.sh then fold")
    ap.add_argument("--cell-map", help="WS-B cell map JSON ({cell_or_range:{kind,name,name_off}})")
    ap.add_argument("--watch", help="override addrs= watch-list (comma-sep 0xLO or 0xLO:0xHI); "
                                     "default = cell-map keys + the 0x1da4 positive-control cell")
    ap.add_argument("--plugin", default="/tmp/qemu-memwatch-traj-plugin.so")
    ap.add_argument("--timeout", type=int, default=75)
    ap.add_argument("--rundir", help="rig rundir (default /tmp/reg-traj-<ts>)")
    ap.add_argument("--out", help="write the event list as .jsonl (one event per line)")
    ap.add_argument("--json", action="store_true", help="print the full result object as JSON to stdout")
    args = ap.parse_args()

    cell_map, cm_source = load_cell_map(args.cell_map)
    classify = build_classifier(cell_map)
    watch_list = args.watch or default_watch_list(cell_map)

    if args.boot:
        qlog = run_boot(watch_list, args.plugin, args.timeout, args.rundir)
        logs = [qlog]
        source = "qemu-rig.sh --boot traj capture, watch=%s" % watch_list
    else:
        logs = sorted(glob.glob(args.fold)) or [args.fold]
        source = "folded from %s" % (", ".join(logs))

    rows = parse_traj(logs)
    reproduced, pc_detail = check_positive_control(rows)

    if not rows:
        result = {
            "trusted": False,
            "positive_control": {"reproduced": False, "detail": "ZERO [MEMWATCH-TRAJ] stores parsed "
                "-- OpenBIOS CD boot is ~1/3 flaky (see plugin header); RETRY."},
            "cell_map_source": cm_source, "watch_list": watch_list, "source": source,
            "events": [],
        }
        _emit(result, args)
        sys.exit("[reg-traj] ZERO stores parsed from %s -- RETRY (not writing a fake-empty result)." % logs)

    events, unmapped = fold_events(rows, classify)

    result = {
        "trusted": reproduced,
        "positive_control": {
            "cell": "0x%04x" % POS_CONTROL_CELL,
            "expected_value": "0x%08x" % POS_CONTROL_VALUE,
            "reproduced": reproduced,
            "detail": pc_detail,
        },
        "cell_map_source": cm_source,
        "watch_list": watch_list,
        "source": source,
        "store_count": len(rows),
        "unmapped_count": len(unmapped),
        "events": events,
    }
    _emit(result, args)

    if not reproduced:
        sys.stderr.write("[reg-traj] WARNING: positive control NOT reproduced -- capture UNTRUSTED. %s\n"
                         % pc_detail)

def _emit(result, args):
    if args.out:
        with open(args.out, "w") as f:
            for ev in result["events"]:
                f.write(json.dumps(ev) + "\n")
        sys.stderr.write("[reg-traj] wrote %d events to %s\n" % (len(result["events"]), args.out))
    if args.json:
        print(json.dumps(result, indent=2))
    else:
        pc = result["positive_control"]
        print("trusted=%s  positive-control(%s->%s) reproduced=%s"
              % (result["trusted"], pc.get("cell"), pc.get("expected_value"), pc["reproduced"]))
        print("  %s" % pc["detail"])
        print("cell-map: %s   watch-list: %s" % (result["cell_map_source"], result.get("watch_list")))
        print("events (seq  kind      cell        value       pc_ss       frag_name  [cell_label]):")
        for ev in result["events"]:
            print("  %3d  %-8s  %s  %s  %s  %s  [%s]%s"
                  % (ev["seq"], ev["kind"], ev["cell"], ev["value"], ev["pc_ss"],
                     ev["frag_name"], ev.get("_cell_label"),
                     "  UNMAPPED" if ev.get("_unmapped") else ""))

if __name__ == "__main__":
    main()
