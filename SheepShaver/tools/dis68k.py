#!/usr/bin/env python3
"""dis68k.py — disassemble 68k code captured by NS_M18_PAGED_READ (or a raw hex blob).

The recurring need: a boot's r24-watch/SYSTRAJ names a 68k PC in guest RAM/ROM, and
you want to SEE the instructions there. NS_M18_PAGED_READ=0xADDR:WORDS dumps the words
(1024-word / 4KB cap) into boot.log as:

    [0x001c9f2c] -> pa=0x001c9f2c val=0x0c6e8023  MEASURED(IDENTITY)

This tool reconstructs the big-endian byte stream from those lines (it dedups the
double-pass paged-read emits and drops the spurious all-zero pre-pass) and disassembles
it as Motorola 68k. It can also take a raw ROM/binary + offset.

Usage:
  # from a paged-read boot.log, disassemble everything captured, starting at the lowest addr:
  tools/dis68k.py --log <run>/boot.log
  # only a window:
  tools/dis68k.py --log <run>/boot.log --start 0x1c9f2e --count 40
  # from a raw binary (e.g. NS_DUMP_ROM output), guest base + file offset:
  tools/dis68k.py --bin /tmp/rom_decompressed.bin --base 0x50000000 --start 0x50020312 --count 30

Requires: pip install capstone
"""
import argparse, re, sys

def words_from_log(path):
    """Return {addr: word} from [PAGED-READ] lines, preferring the LAST (real) pass
    and dropping an address whose only value seen is 0 when a nonzero also exists."""
    best = {}
    seen_nonzero = set()
    pat = re.compile(r'\[0x([0-9a-fA-F]{8})\]\s*->\s*pa=0x[0-9a-fA-F]+\s+val=0x([0-9a-fA-F]{8})')
    for ln in open(path, errors='ignore'):
        m = pat.search(ln)
        if not m:
            continue
        a = int(m.group(1), 16); v = int(m.group(2), 16)
        # Prefer a nonzero value; once we've seen a nonzero for an addr, ignore later zeros.
        if a in seen_nonzero and v == 0:
            continue
        if v != 0:
            seen_nonzero.add(a)
        best[a] = v
    return best

def bytestream_from_words(words, start=None):
    """Build the longest contiguous byte run. Always starts on the 4-aligned word
    grid (68k PCs are only even-aligned, so `start` may not sit on a word boundary);
    caller trims to the exact even `start` at byte granularity."""
    if not words:
        return None, None
    lo = min(words) if start is None else (start & ~3)
    out = bytearray(); a = lo
    while a in words:
        out += words[a].to_bytes(4, 'big')
        a += 4
    return lo, bytes(out)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--log', help='paged-read boot.log to parse')
    ap.add_argument('--bin', help='raw binary (e.g. NS_DUMP_ROM output)')
    ap.add_argument('--base', type=lambda x: int(x, 0), default=0, help='guest addr of --bin offset 0')
    ap.add_argument('--start', type=lambda x: int(x, 0), help='guest addr to start disasm')
    ap.add_argument('--count', type=int, default=0, help='max instructions (0 = all)')
    ap.add_argument('--m040', action='store_true', default=True, help='use 68040 mode (default)')
    args = ap.parse_args()

    try:
        import capstone
    except Exception as e:
        print('need capstone: pip install capstone —', e, file=sys.stderr); sys.exit(2)

    if args.log:
        words = words_from_log(args.log)
        if not words:
            print('no [PAGED-READ] words found in', args.log, file=sys.stderr); sys.exit(1)
        base, code = bytestream_from_words(words, args.start)
    elif args.bin:
        blob = open(args.bin, 'rb').read()
        start = args.start if args.start is not None else args.base
        off = start - args.base
        if off < 0 or off >= len(blob):
            print('start out of range for --bin', file=sys.stderr); sys.exit(1)
        base = start; code = blob[off:]
    else:
        print('need --log or --bin', file=sys.stderr); sys.exit(1)

    if args.start is not None and args.log:
        # trim to the requested start
        skip = args.start - base
        if skip > 0:
            code = code[skip:]; base = args.start

    mode = capstone.CS_MODE_BIG_ENDIAN | (capstone.CS_MODE_M68K_040 if args.m040 else 0)
    md = capstone.Cs(capstone.CS_ARCH_M68K, mode)
    n = 0
    for i in md.disasm(code, base):
        print(f'  {i.address:#010x}: {i.mnemonic:<9} {i.op_str}')
        n += 1
        if args.count and n >= args.count:
            break
    if n == 0:
        print('(no instructions decoded — wrong alignment/base?)', file=sys.stderr)

if __name__ == '__main__':
    main()
