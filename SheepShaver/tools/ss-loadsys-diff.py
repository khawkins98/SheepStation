#!/usr/bin/env python3
"""ss-loadsys-diff.py -- loaded-System-AWARE oracle differential for the
milestone-5 MemMgr/System-RAM compute spin (#311).

    THE PROBLEM THIS SOLVES

The park is loaded-System code (Mac OS 9.0.1) executing out of RAM; the QEMU
oracle boots 9.2.1. So the loaded-System PCs (0x1005xxxx / 0x1006xxxx) are NOT
comparable between the two -- a raw r24 diff over them is meaningless. But BOTH
Systems call the SAME shared 9.0.1 ROM Toolbox (MemMgr, ResMgr, NameRegistry,
the A-trap dispatcher, ...). So the SHAREABLE, version-independent signal is
*which ROM routines the loaded System invokes*.

This tool abstracts away the version-specific loaded-System PCs and compares
the ROM-routine sets:
  * OURS   = the ROM PCs our steady PARK loops on (weighted).
  * ORACLE = every ROM PC the oracle EVER runs on its full boot-to-Finder
             trajectory (from the non-wrapping NS_DR_R24_STREAM -- cap-immune).
  * DIFF   = ROM routines our park spins on that the oracle NEVER runs.
             Those are the HEAVY-only spin routines = the divergence candidates.

Rebasing: oracle PCs are mac99 ROM 0xffcXXXXX; ours are 0x500XXXXX. The rig
stamps ss_delta = 0xafc00000, i.e. our_pc = oracle_pc - 0xafc00000. We rebase
the oracle to our 0x50000000 base before diffing.

Usage:
  ss-loadsys-diff.py --oracle-stream /tmp/oracle_rom_stream.txt \
                     --heavy-park /tmp/heavy_park_romleaders.txt \
                     [--codex docs/newworld-boot/ADDRESS-CODEX.md] \
                     [--min-weight 20]

heavy-park format: "%08x %d" (pc weight) per line (as emitted by the #311
ring-extract). oracle-stream: the QEMU plugin's " %08x" token stream (any
whitespace/line layout); a leading "[R24STREAM..." header line is ignored.
"""
import argparse, re, sys

SS_DELTA = 0xafc00000          # our_pc = oracle_pc - SS_DELTA
ROM_LO, ROM_HI = 0x50000000, 0x50400000


def load_heavy(path):
    park = {}
    for ln in open(path):
        m = re.match(r'\s*([0-9a-fA-F]{8})\s+(\d+)', ln)
        if m:
            park[int(m.group(1), 16)] = int(m.group(2))
    return park


def load_oracle_rom_set(path):
    """Stream the oracle trajectory, rebase to our base, keep distinct ROM PCs."""
    seen = set()
    tok = re.compile(r'[0-9a-fA-F]{8}')
    with open(path, errors='replace') as f:
        for ln in f:
            if ln.startswith('['):        # header/trailer lines
                continue
            for t in tok.findall(ln):
                v = int(t, 16)
                # oracle ROM band (0xffc00000+) -> rebase; also accept already-rebased
                if 0xffc00000 <= v <= 0xffffffff:
                    v -= SS_DELTA
                if ROM_LO <= v < ROM_HI:
                    seen.add(v)
    return seen


def load_codex(path):
    """addr -> short name, from ADDRESS-CODEX table rows `| \`0x........\` | name |`."""
    names = {}
    if not path:
        return names
    row = re.compile(r'\|\s*`?(0x[0-9a-fA-F]{6,8})`?\s*\|\s*\*{0,2}([^|*][^|]*?)\*{0,2}\s*\|')
    for ln in open(path, errors='replace'):
        m = row.match(ln.strip())
        if m:
            a = int(m.group(1), 16)
            nm = m.group(2).strip()
            if a not in names and nm:
                names[a] = nm[:60]
    return names


def nearest_name(pc, names):
    for base in (pc, pc & ~0xf, pc & ~0xff, pc & ~0xfff):
        if base in names:
            off = pc - base
            return names[base] + (f"+0x{off:x}" if off else "")
    return ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--oracle-stream', required=True)
    ap.add_argument('--heavy-park', required=True)
    ap.add_argument('--codex', default=None)
    ap.add_argument('--min-weight', type=int, default=1)
    a = ap.parse_args()

    park = load_heavy(a.heavy_park)
    oracle = load_oracle_rom_set(a.oracle_stream)
    names = load_codex(a.codex)

    print(f"HEAVY park ROM leaders : {len(park)} distinct")
    print(f"ORACLE ROM PCs (full boot, rebased): {len(oracle)} distinct")
    if len(oracle) < 100:
        print("\n⚠ WARNING: oracle set is tiny -- the stream likely didn't capture "
              "(check the rig --quit dump / NS_DR_R24_STREAM path). A near-empty oracle "
              "set makes EVERY heavy PC look 'oracle-never-runs' = a false positive.")

    # HEAVY park routines the oracle NEVER runs, ranked by park weight.
    only_heavy = sorted(((w, pc) for pc, w in park.items()
                         if pc not in oracle and w >= a.min_weight), reverse=True)
    shared = sum(1 for pc in park if pc in oracle)
    print(f"\nSHARED (park routine also run by oracle): {shared}/{len(park)}")
    print(f"HEAVY-ONLY park routines (oracle never runs), weight>={a.min_weight}: "
          f"{len(only_heavy)}")
    print("\n  weight  pc          codex-name")
    print("  ------  ----------  ----------")
    for w, pc in only_heavy[:60]:
        print(f"  {w:6}  0x{pc:08x}  {nearest_name(pc, names)}")
    if not only_heavy:
        print("  (none -- every park routine is also run by the oracle; the divergence "
              "is a PATTERN/frequency difference, not a unique ROM routine. Next: diff "
              "the loop STRUCTURE, or STOP-PC-verify the top shared routines.)")


if __name__ == '__main__':
    main()
