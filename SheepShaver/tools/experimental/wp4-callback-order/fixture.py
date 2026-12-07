# SPDX-License-Identifier: MIT
"""Generate an open PPC reset ROM for a callback-order control; never runs QEMU."""
import hashlib
import json
import struct
from pathlib import Path

BASE = 0xfff00000
ENTRY = BASE + 0x180
SECOND = BASE + 0x1c0

def build(layout="combined"):
    if layout not in ("split", "combined"):
        raise ValueError("unknown layout")
    image = bytearray(struct.pack('>I', 0x60000000) * (1024 * 1024 // 4))
    def word(address, value):
        struct.pack_into('>I', image, address - BASE, value)
    def branch(source, target):
        return 0x48000000 | ((target - source) & 0x03fffffc)
    word(BASE + 0x100, branch(BASE + 0x100, ENTRY))
    word(ENTRY, 0x3be00000)  # li r31,0: bound the later loop to two visits
    if layout == "split":
        word(ENTRY + 8, branch(ENTRY + 8, ENTRY + 12))
    word(ENTRY + 16, branch(ENTRY + 16, SECOND))
    word(SECOND + 4, 0x3bff0001)  # addi r31,r31,1
    word(SECOND + 8, 0x2c1f0002)  # cmpwi r31,2
    word(SECOND + 12, 0x4180fff4)  # blt SECOND
    word(SECOND + 16, 0x48000000)  # bounded park after two visits
    return bytes(image)

if __name__ == '__main__':
    import argparse
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('output', type=Path)
    p.add_argument('--layout', choices=('split', 'combined'), required=True)
    a = p.parse_args()
    data = build(a.layout)
    a.output.write_bytes(data)
    print(json.dumps({'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest(), 'entry': hex(ENTRY), 'second': hex(SECOND), 'layout': a.layout}))
