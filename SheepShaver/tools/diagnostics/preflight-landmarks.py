#!/usr/bin/env python3
"""preflight-landmarks.py -- refuse the "68k landmark on a PPC-exec oracle capture" trap.

The recurring, expensive trap (learned 2026-07-16 the hard way, see landmarks/current-frontier.yaml):
a ladder landmark whose ROM PC is **68k code** (run by the ROM's PPC 68LC040 emulator) is configured
for a QEMU **`pcs=` exec-plugin** oracle capture. The `pcs=` plugin watches PowerPC EXECUTION and is
STRUCTURALLY BLIND to 68k PCs -- it reports 0 hits (a false ORACLE_NEG) for every 68k landmark. The
same blindness bit the HEAVY side via NS_PROBE_PC / NS_M18_DECODE_TRACE three times in the #201/#212
arcs. classify-probe-target.py already tells you a PC's world by its bytes; NOTHING enforced running it
on the ladder before an oracle capture. This does.

What it does: for every landmark in a ss-trajdiff manifest, work out whether the ORACLE side will be
captured by the PPC-exec `pcs=` plugin (kind R/A/INV with a heavy.pc and no log/store oracle proxy),
then classify the landmark PC's world by its ROM bytes (via classify-probe-target.py). If a 68k landmark
is armed for a `pcs=` capture, that is the trap -> REFUSE (exit 1) and name the fix (the r24 execution
ring: qemu-r24-plugin.so). A PPC-native landmark on `pcs=` is fine; a log/store landmark is fine.

Usage:
    preflight-landmarks.py landmarks/current-frontier.yaml [--rom /tmp/rom_dec.bin]
    preflight-landmarks.py landmarks/current-frontier.yaml --warn-only   # never exit nonzero

Get a decompressed ROM dump first (same one classify-probe-target.py wants):
    SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label dump-rom \
      --setenv 'NS_DUMP_ROM=/path/to/unique-rom-dec.bin'

Exit codes: 0 = clean (or --warn-only); 1 = at least one 68k-on-pcs trap; 3 = could not classify
(no ROM dump) so the check could not run.
"""
import argparse
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
DEFAULT_ROM = os.environ.get("NS_ROM_DUMP", "/tmp/rom_dec.bin")


def _load_module(basename, path):
    spec = importlib.util.spec_from_file_location(basename, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("manifest", help="ss-trajdiff manifest yaml (e.g. landmarks/current-frontier.yaml)")
    ap.add_argument("--rom", default=DEFAULT_ROM, help=f"decompressed ROM dump (default {DEFAULT_ROM})")
    ap.add_argument("--warn-only", action="store_true", help="warn but always exit 0")
    a = ap.parse_args()

    # Reuse ss-trajdiff's manifest loader and classify-probe-target's byte classifier
    # (both live next to this file; hyphenated names -> import by path).
    try:
        trajdiff = _load_module("ss_trajdiff", os.path.join(HERE, "diagnostics/ss-trajdiff.py"))
    except Exception as e:
        sys.exit(f"cannot import ss-trajdiff.py loader: {e}")
    try:
        classifier = _load_module("classify_probe_target",
                                  os.path.join(HERE, "diagnostics/classify-probe-target.py"))
    except Exception as e:
        sys.exit(f"cannot import classify-probe-target.py: {e}")

    mani = trajdiff.load_manifest(a.manifest)

    if not os.path.exists(a.rom):
        print(f"[preflight] ⚠ ROM dump not found: {a.rom}")
        print(f"[preflight]   cannot classify landmark bytes -> the 68k-vs-PPC check DID NOT RUN.")
        print("[preflight]   make one with an explicit slot profile:")
        print("[preflight]   SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline "
              f"--label dump-rom --setenv 'NS_DUMP_ROM={a.rom}'")
        return 0 if a.warn_only else 3
    rom = open(a.rom, "rb").read()

    traps, warns, notes, ok = [], [], [], []
    for lm in mani.get("landmarks", []):
        nm = lm.get("name")
        kind = lm.get("kind")
        heavy = lm.get("heavy") or {}
        qemu = lm.get("qemu") or {}
        pc = heavy.get("pc")
        # Which landmarks the QEMU pcs= exec plugin captures: PC-execution landmarks
        # (R/A/INV with a heavy.pc) whose oracle side is NOT a log/store proxy.
        oracle_is_pcs = (kind in ("R", "A", "INV") and pc is not None
                         and "log" not in qemu and "store" not in qemu)
        if not oracle_is_pcs:
            continue
        _, world, rec, _ = classifier.classify(pc, rom)
        if world == "68k":
            traps.append((nm, pc, rec))
        elif world == "AMBIGUOUS":
            # Bytes decode plausibly as both. The classifier under-scores real 68k ROM
            # leaders here (they also look like PPC), so an AMBIGUOUS on a pcs= capture is
            # UNPROVEN-SAFE, not proven-safe -> warn and demand a human/r24 confirmation.
            warns.append((nm, pc))
        elif world == "OUT-OF-ROM":
            # arena/RAM PC (e.g. INV 0x68180000): pcs= cannot rebase it either; the r24
            # ring is the right oracle. Flag as a note, not the hard 68k trap.
            notes.append((nm, pc, world))
        else:
            ok.append((nm, pc, world))

    for nm, pc, world in ok:
        print(f"[preflight] OK   {nm:<24} 0x{pc:08x}  [{world}] -> pcs= capture is valid")
    for nm, pc, world in notes:
        print(f"[preflight] NOTE {nm:<24} 0x{pc:08x}  [{world}] -> not in ROM image; "
              f"capture with the r24 ring (qemu-r24-plugin.so), not pcs=")
    for nm, pc in warns:
        print(f"[preflight] ⚠ WARN {nm:<22} 0x{pc:08x}  bytes are AMBIGUOUS (decode as both 68k "
              f"and PPC) but armed for a pcs= capture.")
        print(f"[preflight]        classify-probe-target.py under-scores real 68k ROM leaders. "
              f"Confirm the world by hand /")
        print(f"[preflight]        with the r24 ring BEFORE trusting a pcs= ORACLE_NEG for this "
              f"landmark.")
    for nm, pc, rec in traps:
        print(f"[preflight] ⛔ TRAP {nm:<22} 0x{pc:08x}  is 68k code armed for a PPC-exec "
              f"pcs= capture.")
        print(f"[preflight]        The pcs= plugin is BLIND to 68k PCs -> false ORACLE_NEG. "
              f"Capture the oracle")
        print(f"[preflight]        side with the r24 execution ring (qemu-r24-plugin.so, "
              f"NS_R24_STOP_PC), not pcs=.")

    if traps:
        print(f"[preflight] {len(traps)} 68k-on-pcs trap(s), {len(warns)} ambiguous warn(s) "
              f"in {a.manifest}.")
        return 0 if a.warn_only else 1
    if warns:
        print(f"[preflight] no confirmed 68k trap, but {len(warns)} ambiguous landmark(s) armed "
              f"for pcs= — confirm before trusting an ORACLE_NEG.")
        return 0
    print(f"[preflight] clean: no 68k landmark armed for a pcs= oracle capture.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
