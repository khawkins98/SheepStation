#!/usr/bin/env python3
"""ss-corruption-scan.py — flag byte-reversed (bswap) corruption in a guest
memory dump, read-only, no emulator boot required.

WHY THIS EXISTS (#101 lesson): the CFM 'pwpc' architecture tag was found
byte-reversed to 'cpwp' in guest memory — a JIT AltiVec vperm bug had silently
byte-swapped a CFM record. That single observation (not a new theory, just
LOOKING AT THE ACTUAL BYTES) reframed a weeks-long "missing producer" hunt
into "the producer ran fine, the JIT corrupted its output". This tool
generalizes that move: given a dump of guest memory, flag any word that only
"makes sense" (a known 4CC tag, a printable string, or a plausible guest
pointer) after a 32-bit byte reversal. See SheepShaver/tools/README-corruption-scan.md
for the playbook this plugs into.

INPUT FORMATS (auto-detected per line; mix freely in one dump):
  1. NS_M18_PAGED_READ lines:
       [0x10053510] -> pa=0x10053510 val=0x63707770  MEASURED(IDENTITY)
  2. NS_PROBE_PC [rN:SIZE] block dumps:
       mem[r19=0x40ed1750 +0x0000..+0x0020]:
         +0x0000: 40ed1750 c43b0000 00000000 00000000
  3. NS_PROBE_PC single-field memory dumps:
       [0x50312250]=0x63707770
  4. Generic "offset: w0 w1 w2 ..." (hex offset, then whitespace-separated
     32-bit hex words) — the fallback for hand-built dumps.

Each recognized word gets an absolute guest VA (base + running offset for
formats 2/4; the literal address for formats 1/3) and is checked against the
CORRUPTION SIGNATURES below.

SIGNATURES (each toggleable via --no-<name>; sig 1/2/3 are HIGH confidence
and set the tool's exit code non-zero so it can gate a script):
  1. tag      BSWAP-VALID TAG — word is not a recognized/printable 4CC as-is,
              but IS a known tag (or printable ASCII) after byte reversal.
  2. ptr      BSWAP-VALID POINTER — word is not inside any known guest range
              as-is, but IS inside one after byte reversal.
  3. run      PER-U32 REVERSAL RUN — >=2 consecutive words each individually
              flagged by sig 1 or 2 (the AltiVec ev_mixed/vperm signature:
              a whole vector register's worth of words came out reversed).
  4. struct   ZEROED STRUCT FIELD (opt-in via --struct) — a named offset that
              is documented as never legitimately zero reads as zero. This is
              informational only — it does NOT affect the exit code, since a
              zero field has many innocent explanations (not-yet-initialized,
              etc.) that a bswap match does not.

USAGE:
  ss-corruption-scan.py --in dump.txt --base 0x10053510
  cat dump.txt | ss-corruption-scan.py --base 0x10053510
  ss-corruption-scan.py --in dump.txt --base 0x0 --struct "size@+8,next@+0"
  ss-corruption-scan.py --in dump.txt --base 0x0 --no-ptr   # disable a signature

EXIT CODE: 0 if clean, 1 if any HIGH-confidence (tag/ptr/run) flag fired,
2 on usage/parse error.
"""
import argparse
import re
import struct
import sys

# ── known-good reference data (CLAUDE.md / docs/newworld-boot/ADDRESS-CODEX.md) ──

# 4-char tags worth recognizing verbatim (CFM architecture IDs, resource types,
# container magics). Extend as new corruption cases turn up new tags.
KNOWN_TAGS = ["pwpc", "Joy!", "ptch", "ndrv", "ncod", "tbxi", "MRST", "peff", "cfrg"]

# (name, lo, hi) — half-open guest-address ranges known to be legitimately
# populated in a HEAVY/NewSheep boot. Deliberately generous (recall over
# precision): a false "in range" just means sig 2 stays quiet, not a wrong
# positive.
KNOWN_RANGES = [
    ("ROM", 0x50000000, 0x50400000),
    ("CFM/HEAP-RAM", 0x10000000, 0x18000000),
    ("LOW-MEM", 0x00000000, 0x00004000),
    ("DR-ARENA", 0x68000000, 0x70000000),
]


def bswap32(w):
    """Reverse the 4 bytes of a 32-bit word (0xAABBCCDD -> 0xDDCCBBAA)."""
    return struct.unpack(">I", struct.pack(">I", w)[::-1])[0]


def word_to_bytes(w):
    return struct.pack(">I", w)


def is_printable_ascii(b):
    return all(0x20 <= c < 0x7F for c in b)


def word_as_known_tag(w):
    """Return the ASCII 4CC for word `w` if it is one of KNOWN_TAGS, else None."""
    b = word_to_bytes(w)
    s = b.decode("ascii", errors="replace")
    return s if s in KNOWN_TAGS else None


def word_as_printable(w):
    """Return the ASCII string for word `w` if all 4 bytes are printable, else None."""
    b = word_to_bytes(w)
    return b.decode("ascii") if is_printable_ascii(b) else None


def in_known_range(addr):
    for name, lo, hi in KNOWN_RANGES:
        if lo <= addr < hi:
            return name
    return None


# ── word classification ──────────────────────────────────────────────────────

class Flag:
    def __init__(self, kind, reason, reversed_hex=None, high=True):
        self.kind = kind          # 'tag' | 'ptr' | 'run' | 'struct'
        self.reason = reason
        self.reversed_hex = reversed_hex
        self.high = high

    def __str__(self):
        tag = "HIGH" if self.high else "info"
        r = f" as-reversed=0x{self.reversed_hex:08x}" if self.reversed_hex is not None else ""
        return f"[{tag}:{self.kind}] {self.reason}{r}"


def classify_word(word, enabled):
    """Return a list of Flag objects for a single 32-bit word (sig 1 + 2 only;
    sig 3 'run' is a cross-word pass done by the caller)."""
    flags = []
    rev = bswap32(word)

    if enabled.get("tag", True):
        # (a) word is not a KNOWN_TAGS entry as-is, but IS one reversed.
        as_is_known = word_as_known_tag(word)
        rev_known = word_as_known_tag(rev)
        if rev_known is not None and as_is_known is None:
            reason = f"word 0x{word:08x} is not a recognized tag, but reversed is '{rev_known}'"
            flags.append(Flag("tag", reason, rev))
        else:
            # (b) word's bytes are not printable ASCII as-is, but ARE printable
            # reversed (generic "some string surfaced under bswap" signal).
            as_is_printable = word_as_printable(word)
            rev_printable = word_as_printable(rev)
            if rev_printable is not None and as_is_printable is None:
                reason = (f"word 0x{word:08x} is not printable ASCII as-is, but reversed "
                          f"is printable ('{rev_printable}')")
                flags.append(Flag("tag", reason, rev))

    if enabled.get("ptr", True):
        as_is_range = in_known_range(word)
        rev_range = in_known_range(rev)
        if rev_range is not None and as_is_range is None:
            reason = (f"word 0x{word:08x} is outside all known ranges, but reversed "
                       f"0x{rev:08x} falls in {rev_range}")
            flags.append(Flag("ptr", reason, rev))

    return flags


# ── input parsing ────────────────────────────────────────────────────────────

CELL = re.compile(r"\bval=0x([0-9a-fA-F]{1,8})\b")
PAGED_READ_LINE = re.compile(r"\[0x([0-9a-fA-F]+)\]\s*->.*?val=0x([0-9a-fA-F]+)")
PROBE_SINGLE_LINE = re.compile(r"\[0x([0-9a-fA-F]+)[^\]]*\]\s*=\s*0x([0-9a-fA-F]+)")
PROBE_BLOCK_HEADER = re.compile(r"mem\[r\d+=0x([0-9a-fA-F]+)\s*\+0x0000\.\.\+0x([0-9a-fA-F]+)\]:")
PROBE_BLOCK_ROW = re.compile(r"\+0x([0-9a-fA-F]+):((?:\s+[0-9a-fA-F]{8})+)")
GENERIC_ROW = re.compile(r"^\s*(?:0x)?([0-9a-fA-F]+):\s+((?:(?:0x)?[0-9a-fA-F]{1,8}\s*)+)$")


def parse_dump(lines, base):
    """Yield (guest_va, word) pairs in file order, covering the four formats
    described in the module docstring. `base` is used only by the generic
    fallback format (offset: words...) and as a default when a line's format
    doesn't itself carry an absolute address."""
    cur_block_base = None
    for line in lines:
        m = PAGED_READ_LINE.search(line)
        if m:
            va = int(m.group(1), 16)
            val = int(m.group(2), 16)
            yield va, val
            continue

        m = PROBE_BLOCK_HEADER.search(line)
        if m:
            cur_block_base = int(m.group(1), 16)
            continue

        m = PROBE_BLOCK_ROW.search(line)
        if m and cur_block_base is not None:
            off = int(m.group(1), 16)
            words = m.group(2).split()
            for i, w in enumerate(words):
                yield cur_block_base + off + i * 4, int(w, 16)
            continue

        m = PROBE_SINGLE_LINE.search(line)
        if m:
            va = int(m.group(1), 16)
            val = int(m.group(2), 16)
            yield va, val
            continue

        m = GENERIC_ROW.match(line.strip())
        if m:
            off = int(m.group(1), 16)
            words = m.group(2).split()
            for i, w in enumerate(words):
                yield base + off + i * 4, int(w.replace("0x", ""), 16)
            continue


# ── struct-field zero check (signature 4) ────────────────────────────────────

def parse_struct_spec(spec):
    """'size@+8,next@+0' -> [('size', 8), ('next', 0)]"""
    out = []
    if not spec:
        return out
    for field in spec.split(","):
        field = field.strip()
        if not field:
            continue
        name, off = field.split("@+")
        out.append((name.strip(), int(off, 0)))
    return out


# ── main scan ─────────────────────────────────────────────────────────────────

def scan(cells, enabled, struct_fields, struct_base):
    """cells: list of (va, word) in file order. Returns (rows, high_confidence_found).
    Each row: (va, word, [Flag, ...])."""
    rows = []
    per_word_flags = []
    for va, word in cells:
        flags = classify_word(word, enabled)
        rows.append([va, word, flags])
        per_word_flags.append(bool(flags))

    # signature 3: run of >=2 consecutive flagged words
    if enabled.get("run", True):
        i = 0
        n = len(rows)
        while i < n:
            if per_word_flags[i]:
                j = i
                while j < n and per_word_flags[j]:
                    j += 1
                run_len = j - i
                if run_len >= 2:
                    for k in range(i, j):
                        reason = (f"word 0x{rows[k][1]:08x} is part of a {run_len}-word run "
                                  f"of individually bswap-flagged words (vperm/ev_mixed signature)")
                        rows[k][2].append(Flag("run", reason))
                i = j
            else:
                i += 1

    # signature 4: zeroed struct fields (informational, not gating)
    if struct_fields:
        by_addr = {va: word for va, word, _ in rows}
        for name, off in struct_fields:
            addr = struct_base + off
            if addr in by_addr and by_addr[addr] == 0:
                for row in rows:
                    if row[0] == addr:
                        reason = f"struct field '{name}' at +0x{off:x} (0x{addr:08x}) reads 0, expected non-zero"
                        row[2].append(Flag("struct", reason, high=False))

    high_found = any(any(f.high for f in flags) for _, _, flags in rows)
    return rows, high_found


def format_table(rows):
    out = []
    out.append(f"{'offset':>8}  {'guest_va':>10}  {'raw_word':>10}  flags")
    out.append("-" * 70)
    if not rows:
        return "\n".join(out)
    base0 = rows[0][0]
    for va, word, flags in rows:
        off = va - base0
        flag_str = "; ".join(str(f) for f in flags) if flags else ""
        out.append(f"0x{off:06x}  0x{va:08x}  0x{word:08x}  {flag_str}")
    return "\n".join(out)


def build_argparser():
    p = argparse.ArgumentParser(
        description="Flag byte-reversed (bswap) corruption in a guest memory dump.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    p.add_argument("--in", dest="infile", default=None,
                    help="dump file to read (default: stdin)")
    p.add_argument("--base", default="0x0",
                    help="base guest address for formats that don't carry their own "
                         "absolute address (generic offset:words fallback); hex or decimal")
    p.add_argument("--struct", default=None,
                    help="optional zero-check hint, e.g. 'size@+8,next@+0' (offsets from --base)")
    p.add_argument("--no-tag", action="store_true", help="disable signature 1 (BSWAP-VALID TAG)")
    p.add_argument("--no-ptr", action="store_true", help="disable signature 2 (BSWAP-VALID POINTER)")
    p.add_argument("--no-run", action="store_true", help="disable signature 3 (PER-U32 REVERSAL RUN)")
    p.add_argument("--self-test", action="store_true", help="run built-in self-tests and exit")
    return p


def main(argv=None):
    parser = build_argparser()
    args = parser.parse_args(argv)

    if args.self_test:
        ok = run_self_tests()
        return 0 if ok else 1

    try:
        base = int(args.base, 0)
    except ValueError:
        print(f"error: --base value '{args.base}' is not a valid integer", file=sys.stderr)
        return 2

    struct_fields = parse_struct_spec(args.struct)

    if args.infile:
        try:
            with open(args.infile) as f:
                lines = f.readlines()
        except OSError as e:
            print(f"error: cannot open --in file: {e}", file=sys.stderr)
            return 2
    else:
        lines = sys.stdin.readlines()

    cells = list(parse_dump(lines, base))
    if not cells:
        print("no recognizable memory cells found in input (see --help for supported formats)",
              file=sys.stderr)
        return 2

    enabled = {
        "tag": not args.no_tag,
        "ptr": not args.no_ptr,
        "run": not args.no_run,
    }
    rows, high_found = scan(cells, enabled, struct_fields, base)
    print(format_table(rows))
    if high_found:
        print("\nRESULT: HIGH-confidence corruption signature(s) found.", file=sys.stderr)
        return 1
    print("\nRESULT: clean (no bswap-corruption signatures fired).", file=sys.stderr)
    return 0


# ── self-tests ────────────────────────────────────────────────────────────────

def run_self_tests():
    ok = True

    # Case 1: the actual #101 NRLib-record-tail corruption. 0x63707770 is 'cpwp'
    # (not a known tag as-is) and reverses to 0x70777063 = 'pwpc' (known tag).
    # 0x40ed1750 is not in any known range as-is, but reverses to 0x5017ed40
    # (inside ROM). Both words are consecutive -> also trips the 'run' signature.
    dump1 = [
        "  [0x10053510] -> pa=0x10053510 val=0x40ed1750  MEASURED(IDENTITY)\n",
        "  [0x10053514] -> pa=0x10053514 val=0x63707770  MEASURED(IDENTITY)\n",
    ]
    cells = list(parse_dump(dump1, 0x10053510))
    assert cells == [(0x10053510, 0x40ed1750), (0x10053514, 0x63707770)], cells
    rows, high = scan(cells, {"tag": True, "ptr": True, "run": True}, [], 0x10053510)
    assert high, "expected HIGH-confidence flag on known #101 corruption dump"
    kinds = {f.kind for _, _, flags in rows for f in flags}
    assert "ptr" in kinds, f"expected ptr flag, got {kinds}"
    assert "tag" in kinds, f"expected tag flag, got {kinds}"
    assert "run" in kinds, f"expected run flag (2 consecutive), got {kinds}"
    print("self-test 1 (known #101 corruption) PASS")

    # Case 2: clean dump — a plausible ROM pointer and a recognized tag, neither
    # requiring reversal. Must NOT flag.
    dump2 = [
        "  [0x10053510] -> pa=0x10053510 val=0x50312250  MEASURED(IDENTITY)\n",
        "  [0x10053514] -> pa=0x10053514 val=0x70777063  MEASURED(IDENTITY)\n",  # 'pwpc' as-is
    ]
    cells2 = list(parse_dump(dump2, 0x10053510))
    rows2, high2 = scan(cells2, {"tag": True, "ptr": True, "run": True}, [], 0x10053510)
    assert not high2, f"expected clean dump to NOT flag, got rows: {rows2}"
    print("self-test 2 (clean dump) PASS")

    # Case 3: NS_PROBE_PC [rN:SIZE] block format, single isolated corrupted word
    # (not a run — the neighbor is clean) still trips sig 1/2 individually.
    dump3 = [
        "mem[r19=0x68001000 +0x0000..+0x0010]:\n",
        "  +0x0000: 40ed1750 00000000 00000001 deadbeef\n",
    ]
    cells3 = list(parse_dump(dump3, 0x0))
    assert cells3[0] == (0x68001000, 0x40ed1750), cells3[0]
    rows3, high3 = scan(cells3, {"tag": True, "ptr": True, "run": True}, [], 0x0)
    assert high3, "expected the isolated bswap-valid pointer to flag"
    print("self-test 3 (PROBE_PC block format + isolated flag) PASS")

    # Case 4: --struct zero-check hint flags a documented-non-zero field reading 0,
    # but does NOT by itself set the HIGH-confidence exit code.
    dump4 = [
        "  [0x00001000] -> pa=0x00001000 val=0x00000000  MEASURED(IDENTITY)\n",
        "  [0x00001008] -> pa=0x00001008 val=0x00000000  MEASURED(IDENTITY)\n",
    ]
    cells4 = list(parse_dump(dump4, 0x1000))
    fields4 = parse_struct_spec("size@+8,next@+0")
    rows4, high4 = scan(cells4, {"tag": True, "ptr": True, "run": True}, fields4, 0x1000)
    assert not high4, "struct-only flag must not force HIGH-confidence exit code"
    struct_flags = [f for _, _, flags in rows4 for f in flags if f.kind == "struct"]
    assert len(struct_flags) == 2, f"expected 2 struct flags, got {struct_flags}"
    print("self-test 4 (--struct zero-check, informational only) PASS")

    return ok


if __name__ == "__main__":
    sys.exit(main())
