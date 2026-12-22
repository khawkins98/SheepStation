#!/usr/bin/env python3
"""
qemu-boot-ladder.py — fine-grained boot-landmark sampler for a live qemu-rig run.

Attaches to a running `qemu-rig.sh` monitor socket and samples a fixed set of
guest landmarks on an interval, printing (a) a CSV of every sample and (b) a
CHANGE log naming the first sample at which each landmark took a new value.

The point is a **sequence oracle**: the order in which a WORKING Mac OS boot
crosses its landmarks (NanoKernel/ROM execution -> 68k world -> boot volume
mounted -> System handlers installed -> Finder running). Compare that ORDER to
a SheepShaver trajectory. Never compare QEMU addresses to our machine layer:
QEMU mac99 MacIO is at 0x80000000, ours is 0xF3000000.

Usage:
    # 1. start a rig run in the background, with its own probe ladder disabled
    CD_IMAGE=/Users/Shared/macemu/macos904.toast \
        SheepShaver/tools/qemu-rig.sh --rundir /tmp/ladder --timeout 150 --ladder '' &
    # 2. attach this sampler to that run's monitor socket
    python3 qemu-boot-ladder.py --sock /tmp/ladder/mon.sock \
        [--interval 1.0] [--duration 120] [--csv out.csv]

`CD_IMAGE=` boots retail media directly (no ROM swap) — how the v02.13 (9.0.4) and
v02.21 (9.1) families reach Finder on mac99. Measured ladder and evidence:
docs/planning/newsheep/2026-08-13-974-qemu-oracle.md; tool index:
SheepShaver/tools/README.md.

Landmarks (all read from the guest VIRTUAL address space with `x`, per the
2026-06-12 rig-bringup pitfall #2 — `xp` reads physical and returns zeros once
the NanoKernel enables the MMU):

    NIP / MSR    CPU state. NIP 0xffcxxxxx = executing ROM (OpenBIOS maps the
                 Mac OS ROM high); low addresses = RAM-resident code.
    0x016a       Ticks (60 Hz once Mac OS is ticking) — liveness.
    0x0210       BootDrive (drive number the boot came from).
    0x0352       DefVCBPtr (non-zero once a boot volume is mounted).
    0x0064       68k level-1 interrupt autovector — evolves ROM stub ->
                 RAM system handler; the transition is the System-takeover tell.
    0x06e4       VBL/$6e4 chain pointer (non-zero at a live desktop).
    0x0910       CurApName (Pascal string) — "Finder" once the Finder runs.

PITFALL (measured 2026-08-13, 9.1 live-Finder validation run): the monitor reads
the address space of whatever context the CPU is in AT THAT INSTANT. When the
sample lands while the NanoKernel is executing with the MMU off
(MSR & 0x0030 == 0), every 68k low-memory read returns zeros or garbage — on a
live 9.1 Finder desktop, 2 of 5 samples read `defvcbptr=0` and `curapname=n/a`.
Those are NOT measured zeros. Only samples with mmu=1 are valid; the CHANGE log
therefore ignores mmu=0 samples entirely.
"""

import argparse
import importlib.util
import os
import sys
import time

_HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
_spec = importlib.util.spec_from_file_location("qemu_mon", os.path.join(_HERE, "qemu_oracle/qemu-mon.py"))
qemu_mon = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(qemu_mon)

WORDS = [
    ("ticks", 0x16A),
    ("bootdrive", 0x210),
    ("defvcbptr", 0x352),
    ("vec64", 0x064),
    ("vbl6e4", 0x6E4),
]


def read_word(s, addr):
    raw = qemu_mon.run_cmd(s, f"x /1wx 0x{addr:x}", wait=1.0)
    for tok in raw.replace(",", " ").split():
        if tok.startswith("0x"):
            return tok
    return "n/a"


def read_curapname(s):
    try:
        data = qemu_mon.read_virtual_bytes(s, 0x910, 32)
    except Exception:
        return "n/a"
    if not data:
        return "n/a"
    n = data[0]
    if n == 0 or n > 31 or len(data) < n + 1:
        return "n/a"
    try:
        return data[1:1 + n].decode("mac_roman")
    except Exception:
        return "n/a"


def read_cpu(s):
    raw = qemu_mon.run_cmd(s, "info registers", wait=1.0)
    nip = msr = "n/a"
    for line in raw.splitlines():
        parts = line.split()
        for i, p in enumerate(parts):
            if p == "NIP" and i + 1 < len(parts):
                nip = "0x" + parts[i + 1]
            if p == "MSR" and i + 1 < len(parts):
                msr = "0x" + parts[i + 1]
    return nip, msr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sock", required=True)
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--duration", type=float, default=120.0)
    ap.add_argument("--csv", default=None)
    args = ap.parse_args()

    # Wait for the socket to appear (the rig creates it at launch).
    t_wait = time.time() + 20
    while not os.path.exists(args.sock) and time.time() < t_wait:
        time.sleep(0.5)

    s = qemu_mon.connect(args.sock)
    fields = ["t", "nip", "msr", "mmu"] + [n for n, _ in WORDS] + ["curapname"]
    rows = []
    last = {}
    t0 = time.time()
    print("# CHANGE log (first sample at which a landmark takes a new value)")
    while time.time() - t0 < args.duration:
        t = round(time.time() - t0, 1)
        nip, msr = read_cpu(s)
        try:
            mmu = 1 if (int(msr, 16) & 0x0030) else 0
        except ValueError:
            mmu = 0
        vals = {"t": t, "nip": nip, "msr": msr, "mmu": mmu}
        for name, addr in WORDS:
            vals[name] = read_word(s, addr)
        vals["curapname"] = read_curapname(s)
        rows.append(vals)
        if not mmu:
            # MMU off: 68k low memory is not mapped in this context. Reads are
            # meaningless, not measured zeros — never let them drive the log.
            time.sleep(max(0.0, args.interval - 0.05))
            continue
        for k in fields:
            if k in ("t", "nip", "msr", "mmu", "ticks"):
                continue
            if last.get(k) != vals[k]:
                print(f"  t={t:6.1f}s  {k:<10} {last.get(k, '(start)')} -> {vals[k]}")
                sys.stdout.flush()
                last[k] = vals[k]
        time.sleep(max(0.0, args.interval - 0.05))

    if args.csv:
        with open(args.csv, "w") as f:
            f.write(",".join(fields) + "\n")
            for r in rows:
                f.write(",".join(str(r[k]) for k in fields) + "\n")
        print(f"\nCSV: {args.csv}  ({len(rows)} samples)")


if __name__ == "__main__":
    main()
