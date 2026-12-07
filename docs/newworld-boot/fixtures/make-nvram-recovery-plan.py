#!/usr/bin/env python3
"""Independent synthetic v1 wire oracle; stdlib only, no engine encoder."""
import argparse
import hashlib
from pathlib import Path
import struct


def frame(operation=1):
    b = bytearray(1120)
    b[0:8] = b"NSNVRC01"
    struct.pack_into("<IIII", b, 8, 1, len(b), operation, 1)
    for offset, value in [(32, "1"*32), (64, "2"*32), (96, "a"*32),
                          (128, "6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571")]:
        b[offset:offset+len(value)] = value.encode("ascii")
    for i, offset in enumerate([192, 256, 320, 384, 448]):
        b[offset:offset+64] = hashlib.sha256(bytes([i, 0, 255, 17])).hexdigest().encode("ascii")
    struct.pack_into("<QQQQQQQQQQ", b, 592, 16576, 0x0102030405060708,
                     17, 19, 23, 29, 31, 37, 41, 43)
    if operation == 2:
        b[672:704] = hashlib.sha256(frame()).digest()
    name = b".pending-asymmetric"
    b[704:704+len(name)] = name
    struct.pack_into("<QQQ", b, 960, 7, 0x1122334455667788, 0x8877665544332211)
    b[984:1048] = hashlib.sha256(bytes([0, 33, 255, 0, 66, 145, 19])).hexdigest().encode("ascii")
    b[-64:] = hashlib.sha256(b[:-64]).hexdigest().encode("ascii")
    return bytes(b)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    for operation, name in [(1, "nvram-recovery-plan-v1.bin"), (2, "nvram-recovery-resume-v1.bin")]:
        path = Path(__file__).with_name(name)
        data = frame(operation)
        if args.check:
            assert path.read_bytes() == data, f"golden mismatch: {name}"
        else:
            path.write_bytes(data)
        print(f"{name}: {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()}")
