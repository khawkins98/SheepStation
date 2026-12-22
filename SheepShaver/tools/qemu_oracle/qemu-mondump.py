#!/usr/bin/env python3
"""qemu-mondump.py — dump a range of guest VIRTUAL memory from a live qemu-rig run to a file.

Companion to `qemu-mon.py` (single command) and `mac-resource-provenance.py` (which wants a raw
binary to match against the boot medium). Chunks the reads so ranges larger than one monitor
response work, and fills unreadable words with zeros rather than silently shifting the offsets —
so byte N of the output is always guest START+N.

    ./qemu-mondump.py --sock /tmp/myrun/mon.sock 0x17b68000 0x8000 /tmp/live.bin

⚠ Use `x` (VIRTUAL), which is what this does. `xp` (physical) at low addresses returns the
NanoKernel's pages, not the 68k low memory — a physical read of `0x210` returns PPC instruction
words and will send you chasing a phantom.

⚠ A block that has been freed and reused reads as whatever now occupies it. For transient code,
capture the bytes AT the event with `qemu-memwatch-plugin.c`'s `mem=` dump instead.
"""
import argparse
import os
import re
import subprocess
import sys

MON = os.path.join(os.path.dirname(os.path.dirname(os.path.realpath(__file__))), 'qemu-mon.py')

ap = argparse.ArgumentParser()
ap.add_argument('--sock', required=True, help='monitor socket of the running rig')
ap.add_argument('--chunk', type=int, default=512, help='words per monitor read (default 512)')
ap.add_argument('start', help='guest virtual start address')
ap.add_argument('length', help='byte count (multiple of 4)')
ap.add_argument('out')
a = ap.parse_args()

start, length = int(a.start, 0), int(a.length, 0)
buf, addr, remaining, missing = bytearray(), start, length // 4, 0
while remaining > 0:
    n = min(a.chunk, remaining)
    r = subprocess.run(['python3', MON, '--sock', a.sock, f'x/{n}xw 0x{addr:x}'],
                       capture_output=True, text=True)
    got = {}
    for line in r.stdout.splitlines():
        m = re.match(r'^([0-9a-f]{8,16}):((?:\s+0x[0-9a-f]{8})+)\s*$', line.strip())
        if not m:
            continue
        base = int(m.group(1), 16)
        for i, w in enumerate(re.findall(r'0x([0-9a-f]{8})', m.group(2))):
            got[base + 4 * i] = bytes.fromhex(w)
    for i in range(n):
        word = got.get(addr + 4 * i)
        missing += word is None
        buf += word or b'\0\0\0\0'
    addr += 4 * n
    remaining -= n

open(a.out, 'wb').write(bytes(buf))
print(f'wrote {len(buf)} B of guest 0x{start:x} -> {a.out}'
      + (f'  ({missing} words unreadable, zero-filled)' if missing else ''))
sys.exit(0)
