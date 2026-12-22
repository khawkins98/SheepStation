#!/usr/bin/env python3
"""
ss-callsite.py — PC-execution-anchored CALLER capture for the #101 P-trigger differential.

Operation NewSheep diagnostic tooling. Read-only w.r.t. the guest (QEMU behavioral oracle).

WHY THIS EXISTS
  The #101 root (2026-07-03) is that the CFM fragment registrar P=0x500dd560 NEVER RUNS on
  HEAVY. P has ZERO static callers in the ROM and its address appears nowhere as a data word
  or lis/addi immediate: it is dispatched ONLY through a runtime-constructed TVector, so
  "who calls P" is NOT statically answerable. But a ROM caller PC transfers cross-rig
  (SS 0x50xxxxxx <-> QEMU virt 0xffcXXXXX), so if we capture, on the healthy ORACLE, the LR
  (return address = caller) at P's entry, we name P's trigger IN SS SPACE — then check that
  caller on HEAVY (does it run? DECODE_TRACE) to find where HEAVY diverges.

  This is the rig-shareable half of the forward lens. The store-address half (reg-traj cell
  watch) is blocked cross-rig because heap-struct addresses are machine-layout-dependent; a
  CALLER PC is not. See docs/archive/2026-07/planning/newsheep/2026-07-02-s101-interning-probe-findings.md.

WHAT IT DOES
  Drives qemu-rig.sh with the traj plugin's `callsite=` mode over a set of SS target PCs
  (converted SS->virt), captures [CALLSITE] lines (lr + r3..r7 at each target PC's execution),
  and maps every captured lr and pc virt->SS. Output: for each target, the caller(s) that
  dispatch to it, in SS space, ready to DECODE_TRACE on HEAVY.

  TRUTH PROTOCOL: the plugin emits [CALLSITE-ARM] for every armed PC. A target ARMED but with
  no [CALLSITE] line is an ORACLE TRUE-NEG (reached-not on the oracle) -- reported as such, not
  silently omitted. Zero stores / a flaky boot (OpenBIOS CD is ~1/3 flaky) exits non-zero.

USAGE
  # Capture P's caller on the oracle (drives qemu-rig.sh, reaps):
  ss-callsite.py --boot --pc 0x500dd560 --timeout 90

  # Multiple targets at once (P plus a candidate dispatcher):
  ss-callsite.py --boot --pc 0x500dd560 --pc 0x500dc16c --timeout 90 --json

  # Fold an existing qemu.log that already has [CALLSITE] lines (no boot):
  ss-callsite.py --fold /tmp/reg-traj-.../qemu.log --json

  --pc 0xSS       repeatable; an SS target PC (0x50xxxxxx ROM or 0x68xxxxxx arena). Converted
                  SS->virt for the plugin; arena PCs are identity (same VA both rigs).
  --plugin PATH   traj plugin .so (default /tmp/qemu-memwatch-traj-plugin.so)
  --timeout SECS  rig timeout (default 90; the CFM connect phase is mid-boot)
"""

import argparse, os, re, subprocess, sys, time, glob

# ROM rebasing: SS 0x50000000 base <-> QEMU virt 0xffc00000 base (delta 0xafc00000).
ROM_SS_BASE, ROM_VIRT_BASE = 0x50000000, 0xffc00000
ROM_DELTA = ROM_VIRT_BASE - ROM_SS_BASE          # 0xafc00000
ROM_SS_LO,  ROM_SS_HI  = 0x50000000, 0x5fffffff
ROM_VIRT_LO, ROM_VIRT_HI = 0xffc00000, 0xffffffff

def ss_to_virt(pc):
    """SS ROM PC (0x50xxxxxx) -> QEMU guest-virtual (0xffcXXXXX). Non-ROM (arena 0x68xxxxxx,
    System-RAM) is identity (same VA on both rigs)."""
    if ROM_SS_LO <= pc <= ROM_SS_HI:
        return pc + ROM_DELTA
    return pc

def virt_to_ss(pc):
    """QEMU guest-virtual -> SS. ROM (0xffcXXXXX) rebases; everything else identity."""
    if ROM_VIRT_LO <= pc <= ROM_VIRT_HI:
        return pc - ROM_DELTA
    return pc

# [CALLSITE] seq=N pc_qemu=0xVVVV hits=K lr=.. sp=.. toc=.. r3=.. r4=.. r5=.. r6=.. r7=.. first|hit
CS_RE = re.compile(
    r"\[CALLSITE\]\s+seq=(\d+)\s+pc_qemu=0x([0-9a-fA-F]+)\s+hits=(\d+)"
    r"\s+lr=0x([0-9a-fA-F]+)\s+sp=0x([0-9a-fA-F]+)\s+toc=0x([0-9a-fA-F]+)"
    r"\s+r3=0x([0-9a-fA-F]+)\s+r4=0x([0-9a-fA-F]+)"
    r"\s+r5=0x([0-9a-fA-F]+)\s+r6=0x([0-9a-fA-F]+)\s+r7=0x([0-9a-fA-F]+)"
    r"\s+ret0=0x([0-9a-fA-F]+)\s+ret1=0x([0-9a-fA-F]+)\s+ret2=0x([0-9a-fA-F]+)")
ARM_RE = re.compile(r"\[CALLSITE-ARM\]\s+idx=\d+\s+pc_qemu=0x([0-9a-fA-F]+)")


def parse(paths):
    """Parse [CALLSITE] + [CALLSITE-ARM] lines. Returns (events, armed_virt_set)."""
    events, armed = [], set()
    for path in paths:
        with open(path, errors="replace") as f:
            for ln in f:
                a = ARM_RE.search(ln)
                if a:
                    armed.add(int(a.group(1), 16))
                    continue
                m = CS_RE.search(ln)
                if not m:
                    continue
                pc_virt = int(m.group(2), 16)
                lr_virt = int(m.group(4), 16)
                events.append({
                    "seq": int(m.group(1)),
                    "pc_virt": pc_virt, "pc_ss": virt_to_ss(pc_virt),
                    "hits": int(m.group(3)),
                    "lr_virt": lr_virt, "lr_ss": virt_to_ss(lr_virt),
                    "sp": int(m.group(5), 16), "toc": int(m.group(6), 16),
                    "r3": int(m.group(7), 16), "r4": int(m.group(8), 16),
                    "r5": int(m.group(9), 16), "r6": int(m.group(10), 16),
                    "r7": int(m.group(11), 16),
                    # stack-linkage call chain (saved return addrs), mapped virt->SS
                    "ret0_ss": virt_to_ss(int(m.group(12), 16)),
                    "ret1_ss": virt_to_ss(int(m.group(13), 16)),
                    "ret2_ss": virt_to_ss(int(m.group(14), 16)),
                })
    events.sort(key=lambda e: e["seq"])
    return events, armed


def run_boot(virt_pcs, plugin, timeout, memdump=None):
    """Drive qemu-rig.sh with the traj plugin's callsite= mode; poll, reap.

    memdump (optional): a raw plugin `memdump=` spec string (colon-separated
    ADDR[/WORDS] entries, virtual addresses). When present it is appended so the
    plugin dumps those code/data windows at P's first-hit — used to capture the
    System-RAM dispatcher CODE BYTES for signature matching (see
    docs/archive/2026-07/2026-07-03-p-dispatcher-signature.md). The [MEMDUMP]
    lines land in the same qemu.log; disassemble offline with capstone."""
    here = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    rig = os.path.join(here, "qemu_oracle/qemu-rig.sh")
    if not os.path.exists(plugin):
        sys.exit("traj plugin not found: %s (build: see qemu-memwatch-traj-plugin.c header)" % plugin)
    rundir = "/tmp/ss-callsite-%s" % time.strftime("%Y%m%dT%H%M%S")
    cs = ":".join("0x%x" % p for p in virt_pcs)
    plugin_arg = "-plugin %s,callsite=%s" % (plugin, cs)
    if memdump:
        plugin_arg += ",memdump=%s" % memdump
    env = dict(os.environ, QEMU_EXTRA_ARGS="%s -d plugin" % plugin_arg)
    cmd = [rig, "--rundir", rundir, "--timeout", str(timeout), "--ladder", "70"]
    sys.stderr.write("[ss-callsite] launching QEMU rig (timeout %ss); callsite=%s\n" % (timeout, cs))
    subprocess.run(cmd, env=env, capture_output=True, text=True)
    qlog = os.path.join(rundir, "qemu.log")
    # qemu-rig.sh backgrounds QEMU; poll for [CALLSITE] lines until stable, then reap.
    waited, stable, last = 0, 0, -1
    poll = 3
    while waited < timeout:
        time.sleep(poll); waited += poll
        try:
            n = sum(1 for ln in open(qlog, errors="replace") if "[CALLSITE] " in ln)
        except OSError:
            n = 0
        if n > 0 and n == last:
            stable += 1
            if stable >= 2:
                break
        else:
            stable = 0
        last = n
    sys.stderr.write("[ss-callsite] boot ran ~%ds; %d [CALLSITE] lines so far\n" % (waited, max(last, 0)))
    pidf = os.path.join(rundir, "qemu.pid")
    if os.path.exists(pidf):
        try:
            qpid = int(open(pidf).read().strip())
            subprocess.run(["kill", str(qpid)], capture_output=True)
            sys.stderr.write("[ss-callsite] reaped QEMU PID %d\n" % qpid)
        except (ValueError, OSError):
            pass
    if not os.path.exists(qlog):
        sys.exit("[ss-callsite] rig produced no qemu.log at %s" % qlog)
    return qlog


def main():
    ap = argparse.ArgumentParser(description="PC-execution-anchored caller capture (#101 P-trigger).")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--fold", metavar="QEMU_LOG", help="fold an existing qemu.log (accepts a glob)")
    mode.add_argument("--boot", action="store_true", help="drive qemu-rig.sh then fold")
    ap.add_argument("--pc", action="append", required=True,
                    help="SS target PC (repeatable; 0x50xxxxxx ROM or 0x68xxxxxx arena)")
    ap.add_argument("--plugin", default="/tmp/qemu-memwatch-traj-plugin.so")
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument("--json", action="store_true", help="print the full result object as JSON")
    ap.add_argument("--memdump", metavar="SPEC", default=None,
                    help="plugin memdump= spec (colon-separated ADDR[/WORDS], virtual addrs) "
                         "dumped at the first callsite hit; e.g. 0x1d1e00/0x200:0xea9000/0x600. "
                         "[MEMDUMP] lines go to qemu.log for offline capstone disassembly.")
    args = ap.parse_args()

    ss_pcs = [int(p, 16) for p in args.pc]
    virt_pcs = [ss_to_virt(p) for p in ss_pcs]

    if args.boot:
        qlog = run_boot(virt_pcs, args.plugin, args.timeout, memdump=args.memdump)
        logs = [qlog]
        source = "qemu-rig.sh --boot callsite capture"
    else:
        logs = sorted(glob.glob(args.fold)) or [args.fold]
        source = "folded from %s" % (", ".join(logs))

    events, armed = parse(logs)

    # Per-target summary: distinct callers (lr_ss) and whether the target was reached.
    targets = []
    for ss, virt in zip(ss_pcs, virt_pcs):
        evs = [e for e in events if e["pc_virt"] == virt]
        callers = {}
        for e in evs:
            callers.setdefault(e["lr_ss"], []).append(e)
        targets.append({
            "target_ss": "0x%08x" % ss,
            "target_virt": "0x%08x" % virt,
            "armed": virt in armed,
            "reached": bool(evs),
            "verdict": ("REACHED" if evs else
                        ("ORACLE-TRUE-NEG (armed, never executed)" if virt in armed
                         else "NOT-ARMED (plugin never saw this PC translated)")),
            "callers_ss": ["0x%08x" % c for c in sorted(callers)],
            "sample_args": ({"lr_ss": "0x%08x" % evs[0]["lr_ss"],
                             "sp": "0x%08x" % evs[0]["sp"], "toc": "0x%08x" % evs[0]["toc"],
                             "r3": "0x%08x" % evs[0]["r3"], "r4": "0x%08x" % evs[0]["r4"],
                             "r5": "0x%08x" % evs[0]["r5"], "r6": "0x%08x" % evs[0]["r6"],
                             "r7": "0x%08x" % evs[0]["r7"]} if evs else None),
            # the stack-linkage call chain (SS space) — names the dispatcher path when lr=0
            "call_chain_ss": (["0x%08x" % evs[0]["ret0_ss"], "0x%08x" % evs[0]["ret1_ss"],
                               "0x%08x" % evs[0]["ret2_ss"]] if evs else None),
        })

    trusted = bool(events)
    result = {
        "trusted": trusted,
        "source": source,
        "armed_count": len(armed),
        "event_count": len(events),
        "targets": targets,
    }

    if args.json:
        import json
        print(json.dumps(result, indent=2))
    else:
        print("trusted=%s  armed=%d  events=%d  (%s)"
              % (trusted, len(armed), len(events), source))
        for t in targets:
            print("  target %s (virt %s): %s" % (t["target_ss"], t["target_virt"], t["verdict"]))
            if t["reached"]:
                print("    callers (SS): %s" % ", ".join(t["callers_ss"]))
                sa = t["sample_args"]
                print("    sample: lr=%s sp=%s toc=%s r3=%s r4=%s r5=%s r6=%s r7=%s"
                      % (sa["lr_ss"], sa["sp"], sa["toc"], sa["r3"], sa["r4"],
                         sa["r5"], sa["r6"], sa["r7"]))
                print("    call-chain (SS, stack linkage): %s" % " <- ".join(t["call_chain_ss"]))

    if not trusted:
        sys.exit("[ss-callsite] ZERO [CALLSITE] events parsed -- OpenBIOS CD boot is ~1/3 flaky; "
                 "RETRY. (Armed set: %d PCs; an armed target with no events is an ORACLE TRUE-NEG, "
                 "but zero events across ALL targets means the boot/capture failed.)" % len(armed))


if __name__ == "__main__":
    main()
