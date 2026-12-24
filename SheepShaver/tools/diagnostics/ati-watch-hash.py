#!/usr/bin/env python3
"""Print the standard FNV-1a64 screenshot hash for an ATI watch manifest."""

import argparse
from pathlib import Path


OFFSET_BASIS = 14695981039346656037
PRIME = 1099511628211
MASK64 = (1 << 64) - 1


def hash_bytes(data: bytes) -> int:
    value = OFFSET_BASIS
    for byte in data:
        value ^= byte
        value = value * PRIME & MASK64
    return value


def hash_file(path: Path) -> int:
    value = OFFSET_BASIS
    with path.open("rb") as source:
        while chunk := source.read(4096):
            for byte in chunk:
                value ^= byte
                value = value * PRIME & MASK64
    return value


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("screenshot", type=Path)
    args = parser.parse_args()
    print(f"{hash_file(args.screenshot):016x}")


if __name__ == "__main__":
    main()
