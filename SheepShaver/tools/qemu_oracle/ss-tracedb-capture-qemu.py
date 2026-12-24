#!/usr/bin/env python3
"""
ss-tracedb-capture-qemu.py — QEMU capture half of the L3 trace DB.

Operation NewSheep diagnostic tooling. Read-only w.r.t. the guest (QEMU behavioral oracle).
Turns a REGION-filtered QEMU memwatch run into a queryable trace DB (.jsonl, see ss-tracedb.py).

TWO MODES:
  --fold  LOG    : fold an EXISTING qemu.log (with [MEMWATCH] or [MEMWATCH-TRAJ] lines) into a
                   trace DB. No boot.
                   Use this to (re)build a DB from a capture you already have.
  --boot         : drive qemu-rig.sh with the memwatch plugin over a region SET, then fold the
                   resulting qemu.log. Honors the rig; reaps its QEMU PID afterwards.

The memwatch plugins ([MEMWATCH] ... val=... or [MEMWATCH-TRAJ] ... new=...) already exist; this tool wires
it to a REGION SET (not the plugin's single-range default) by launching one plugin instance per
region and MERGING the store streams into one seq-ordered DB. Each store's writer PC is mapped
virt->SS by the shared ss-tracedb map (arena writers are identity-mapped SS producers).

LANDMARKS: QEMU does not emit boot-rung markers into the store stream, so v1 derives a small set
of BEHAVIORAL landmarks from the stream itself and records them in meta.landmarks (name -> seq):
  - "capture-start"         -> seq 0
  - "native-ctx-provision"  -> first store to the #165 native-context cell EDP+0x4c (0x68fff04c),
                               the BQ-2 event. (Only emitted if that cell is in a watched region.)
  - "<name>=<seq>"          -> any user-supplied --landmark markers.
These let a trace-DB consumer resolve a landmark NAME such as native-ctx-provision to a seq. More
landmarks can be added as the manifest grows — they are metadata, not schema changes.

TRUTH PROTOCOL: the DB records the exact region_set watched, so a later query against an address
OUTSIDE that set answers "uncaptured-region" rather than a false "no writes". If the rig produced
zero stores (the OpenBIOS CD boot is ~1/3 flaky — see qemu-memwatch-plugin.c), we say so and exit
non-zero rather than emit an empty DB that looks like "nobody wrote it".

USAGE
  # Fold an existing capture (the fast path; no re-boot):
  ss-tracedb-capture-qemu.py --fold /tmp/qemu-rig-.../qemu.log \\
      --region 0x68fff000:0x68fff0ff --out /tmp/edp.tracedb.jsonl

  # Capture fresh over the #165 EDP native-context region:
  ss-tracedb-capture-qemu.py --boot --region 0x68fff000:0x68fff0ff \\
      --timeout 70 --out /tmp/edp.tracedb.jsonl

  --region 0xLO:0xHI   repeatable; the watched region SET (each becomes a plugin instance on --boot)
  --landmark NAME=SEQ  repeatable; inject a named landmark at an explicit seq
  --plugin PATH        memwatch .so (default /tmp/qemu-memwatch-plugin.so; see plugin header to build)
  --timeout SECS       --boot rig timeout (default 70; native-ctx provision is late in boot)
"""

import argparse, os, re, subprocess, sys, glob
_TOOLS = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
for _sub in (_TOOLS, os.path.join(_TOOLS, "diagnostics")):
    if _sub not in sys.path:
        sys.path.insert(0, _sub)
import importlib
tdb = importlib.import_module("ss-tracedb")

MEMWATCH_RE = re.compile(
    r"\[MEMWATCH\]\s+#(\d+)\s+(st|ld)\s+pc=0x([0-9a-fA-F]+)\s+addr=0x([0-9a-fA-F]+)"
    r"\s+val=0x([0-9a-fA-F]+)\s+sz=(\d+)")
MEMWATCH_TRAJ_RE = re.compile(
    r"\[MEMWATCH-TRAJ\]\s+seq=(\d+)\s+(st|ld)\s+addr=0x([0-9a-fA-F]+)"
    r"\s+old=(?:\?|0x[0-9a-fA-F]+)\s+new=0x([0-9a-fA-F]+)"
    r"\s+pc=0x([0-9a-fA-F]+)\s+sz=(\d+)")

# The #165 native-context cell whose first write is the BQ-2 landmark.
NATIVE_CTX_CELL = 0x68fff04c


def parse_memwatch(paths):
    """Parse legacy or trajectory memwatch stores into ``(pc, addr, value, size)`` rows.

    A trajectory record's ``new`` field is the access-sized stored value.  If a log contains
    trajectory records, they are authoritative for that log and legacy records are ignored; this
    prevents a dual-logging capture from counting the same operation twice.  Trajectory sequence
    numbers establish order and duplicate sequence receipts are folded once.  Legacy-only logs
    retain their historical line-order behavior.
    """
    rows = []
    seen_paths = set()
    for path in paths:
        real_path = os.path.realpath(path)
        if real_path in seen_paths:
            continue
        seen_paths.add(real_path)
        legacy = []
        trajectory = []
        saw_trajectory = False
        with open(path, errors="replace") as f:
            for ln in f:
                tm = MEMWATCH_TRAJ_RE.search(ln)
                if tm:
                    saw_trajectory = True
                    if tm.group(2) == "st":
                        trajectory.append((int(tm.group(1)), int(tm.group(5), 16),
                                           int(tm.group(3), 16), int(tm.group(4), 16),
                                           int(tm.group(6))))
                    continue
                m = MEMWATCH_RE.search(ln)
                if not m:
                    continue
                if m.group(2) != "st":
                    continue
                pc = int(m.group(3), 16)
                addr = int(m.group(4), 16)
                val = int(m.group(5), 16)
                sz = int(m.group(6))
                legacy.append((pc, addr, val, sz))
        if saw_trajectory:
            seen_seq = set()
            for seq, pc, addr, val, sz in sorted(trajectory, key=lambda event: event[0]):
                if seq in seen_seq:
                    continue
                seen_seq.add(seq)
                rows.append((pc, addr, val, sz))
        else:
            rows.extend(legacy)
    return rows


def build_db(rows, region_set, source, extra_landmarks, out_path, rom_id=None):
    """Fold raw store tuples into a trace DB .jsonl. Assigns a fresh monotonic seq and derives
    the behavioral landmark set."""
    landmarks = {"capture-start": 0}
    landmarks.update(extra_landmarks)

    meta = {
        "rig": "qemu",
        "source": source,
        "region_set": region_set,
        "landmarks": landmarks,     # finalized after the pass (native-ctx-provision seq)
        "captured_utc": tdb.utc_now(),
        "store_count": len(rows),
        # PROVENANCE (staleness): a QEMU capture is a near-immutable ORACLE keyed on rom_id, not a
        # build (build_sha=None). Refresh only on ROM/region change. See README "Refresh protocol".
        "build_sha": None,
        "rom_id": rom_id or "9.0.1-oracle",
        "config": "qemu-rig mac99; region_set=%s" % (region_set,),
        "note": ("QEMU mac99 behavioral oracle; arena writer PCs (0x68xxxxxx) are identity-mapped "
                 "SS producers; ROM writers mapped virt->SS; RAM writers un-mappable. "
                 "Value/writer-PC evidence transfers cross-rig; QEMU MMIO addrs do NOT."),
    }

    # First pass to find native-ctx-provision seq (first write to EDP+0x4c).
    native_seq = None
    for i, (pc, addr, val, sz) in enumerate(rows):
        if addr == NATIVE_CTX_CELL:
            native_seq = i
            break
    if native_seq is not None:
        meta["landmarks"]["native-ctx-provision"] = native_seq

    w = tdb.open_writer(out_path, meta)
    for i, (pc, addr, val, sz) in enumerate(rows):
        lm = None
        # attach the active landmark NAME to a record at its trigger seq (informational)
        for name, s in meta["landmarks"].items():
            if s == i:
                lm = name
                break
        rec = tdb.make_record(seq=i, addr=addr, value=val, writer_virt=pc,
                              rig="qemu", sz=sz, landmark=lm)
        w.write(rec)
    w.close()
    return meta


def run_boot(regions, plugin, timeout, out_path):
    """Drive qemu-rig.sh with a memwatch plugin instance per region, fold, reap."""
    here = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    rig = os.path.join(here, "qemu_oracle/qemu-rig.sh")
    if not os.path.exists(plugin):
        sys.exit("memwatch plugin not found: %s (build it — see qemu-memwatch-plugin.c header)" % plugin)
    rundir = "/tmp/ss-tracedb-qemu-%s" % tdb.utc_now().replace(":", "").replace("-", "")
    plugin_args = " ".join(
        "-plugin %s,addr=%s:%s,access=w,max=500000" % (plugin, lo, hi)
        for (lo, hi) in [r.split(":") for r in regions]
    )
    env = dict(os.environ, QEMU_EXTRA_ARGS="%s -d plugin" % plugin_args)
    cmd = [rig, "--rundir", rundir, "--timeout", str(timeout), "--ladder", ""]
    sys.stderr.write("[tracedb] launching QEMU rig (timeout %ss, %d region(s))...\n"
                     % (timeout, len(regions)))
    subprocess.run(cmd, env=env, capture_output=True, text=True)
    qlog = os.path.join(rundir, "qemu.log")
    # qemu-rig.sh BACKGROUNDS QEMU (& ; writes qemu.pid) and returns; with --ladder "" it returns
    # almost immediately. We MUST wait for the boot to actually capture stores before reaping —
    # native-ctx-provision is late in boot (~seq 4428). Poll the [MEMWATCH] count up to `timeout`,
    # reaping early once it has captured and stopped growing (boot reached the region's activity),
    # else at the timeout. (Bug fix 2026-07-02: the reap previously fired with NO wait -> 0 stores.)
    import time as _time
    waited, stable, last = 0, 0, -1
    poll = 3
    while waited < timeout:
        _time.sleep(poll); waited += poll
        try:
            n = sum(1 for ln in open(qlog, errors="replace") if "[MEMWATCH]" in ln)
        except OSError:
            n = 0
        if n > 0 and n == last:
            stable += 1
            if stable >= 2:          # captured, and no new stores for ~2 polls -> done
                break
        else:
            stable = 0
        last = n
    sys.stderr.write("[tracedb] boot ran ~%ds; %d [MEMWATCH] store lines so far\n" % (waited, max(last, 0)))
    pidf = os.path.join(rundir, "qemu.pid")
    if os.path.exists(pidf):
        try:
            qpid = int(open(pidf).read().strip())
            subprocess.run(["kill", str(qpid)], capture_output=True)
            sys.stderr.write("[tracedb] reaped QEMU PID %d\n" % qpid)
        except (ValueError, OSError):
            pass
    if not os.path.exists(qlog):
        sys.exit("[tracedb] rig produced no qemu.log at %s" % qlog)
    return qlog


def main():
    ap = argparse.ArgumentParser(description="Fold a QEMU memwatch capture into an L3 trace DB.")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--fold", metavar="QEMU_LOG",
                      help="fold a qemu.log with [MEMWATCH] or [MEMWATCH-TRAJ] lines (accepts a glob)")
    mode.add_argument("--boot", action="store_true", help="drive qemu-rig.sh then fold")
    ap.add_argument("--region", action="append", required=True,
                    help="0xLO:0xHI watched region (repeatable; the DB's region_set)")
    ap.add_argument("--landmark", action="append", default=[],
                    help="NAME=SEQ named landmark to inject (repeatable)")
    ap.add_argument("--plugin", default="/tmp/qemu-memwatch-plugin.so")
    ap.add_argument("--timeout", type=int, default=70)
    ap.add_argument("--out", required=True, help="output trace DB path (.jsonl)")
    ap.add_argument("--rom-id", default="9.0.1-oracle",
                    help="ROM provenance id stamped in _meta (staleness key for the oracle DB)")
    args = ap.parse_args()

    region_set = args.region
    extra_landmarks = {}
    for spec in args.landmark:
        name, _, seq = spec.partition("=")
        extra_landmarks[name] = int(seq, 0)

    if args.boot:
        qlog = run_boot(region_set, args.plugin, args.timeout, args.out)
        logs = [qlog]
        source = "qemu-rig.sh --boot memwatch capture, region_set=%s" % region_set
    else:
        logs = sorted(glob.glob(args.fold)) or [args.fold]
        source = "folded from %s" % (", ".join(logs))

    rows = parse_memwatch(logs)
    if not rows:
        sys.exit("[tracedb] ZERO stores parsed from %s — the OpenBIOS CD boot is ~1/3 flaky "
                 "(see qemu-memwatch-plugin.c); RETRY the capture. NOT writing an empty DB that "
                 "would read as 'nobody wrote it'." % logs)

    meta = build_db(rows, region_set, source, extra_landmarks, args.out, rom_id=args.rom_id)
    sys.stderr.write("[tracedb] wrote %s: %d stores, region_set=%s\n"
                     % (args.out, meta["store_count"], region_set))
    lm = meta["landmarks"]
    sys.stderr.write("[tracedb] landmarks: %s\n"
                     % ", ".join("%s@%d" % (k, v) for k, v in sorted(lm.items(), key=lambda x: x[1])))
    if "native-ctx-provision" not in lm:
        sys.stderr.write("[tracedb] NOTE: EDP+0x4c (native-ctx-provision) not seen — capture may "
                         "have ended before the native-context phase, or that cell was not watched.\n")
    print(args.out)


if __name__ == "__main__":
    main()
