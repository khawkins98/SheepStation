# ss-corruption-scan.py — byte-reversal (bswap) corruption scanner

Read-only, no-boot scanner for guest-memory words that become a known 4CC, printable string, or
plausible guest pointer only after 32-bit byte reversal.

This tool reads words you already dumped. For a whole retained `ram-at-exit.bin` and the [#2051](https://github.com/khawkins98/NewSheep/issues/2051)/[#2053](https://github.com/khawkins98/NewSheep/issues/2053)
lazy-switch damage shapes (vector splat rows, `{x,0,TB-double}` stamps, SysZone integrity), use
`ss-ram-corruption-scan.py`; see DIAGNOSTICS, "Exit-RAM lazy-switch signatures".

## Why

[#101](https://github.com/khawkins98/NewSheep/issues/101)'s apparent missing producer was an AltiVec `vperm` byte reversal: `'pwpc'` became `'cpwp'`
(`0x63707770`, not `0x70777063`). The raw bytes showed corruption, not absence. This tool makes
that check repeatable.

## Usage

```bash
# From a saved NS_M18_PAGED_READ / NS_PROBE_PC dump file:
python3 tools/ss-corruption-scan.py --in dump.txt --base 0x10053510

# From stdin (e.g. piped straight from a slot-boot log):
grep -A4 '\[PAGED-READ\]' rundir/boot.log | python3 tools/ss-corruption-scan.py --base 0x10053510

# Add a zero-check for fields that cannot legitimately be 0:
python3 tools/ss-corruption-scan.py --in dump.txt --base 0x10053510 \
    --struct "size@+8,next@+0"

# Disable pointer-range checking for a region not expected to hold guest pointers:
python3 tools/ss-corruption-scan.py --in dump.txt --base 0x0 --no-ptr
```

Run built-in self-tests, including the [#101](https://github.com/khawkins98/NewSheep/issues/101) corruption bytes:

```bash
python3 tools/ss-corruption-scan.py --self-test
```

## Input formats (auto-detected)

- `NS_M18_PAGED_READ` lines: `[0xADDR] -> pa=0x... val=0xVVVVVVVV  MEASURED(...)`
- `NS_PROBE_PC` `[rN:SIZE]` block dumps: `mem[rN=0xBASE +0x0000..+0xSIZE]:` header
  followed by `  +0xNNNN: w0 w1 w2 ...` rows
- `NS_PROBE_PC` single memory fields: `[0xADDR]=0xVVVVVVVV`
- Generic fallback: `offset: w0 w1 w2 ...` (hex offset + whitespace-separated
  32-bit hex words), anchored at `--base`

Formats can be mixed; slot-boot logs commonly contain several.

## Signatures

| # | name | what it catches | gates exit code? |
|---|------|------------------|-------------------|
| 1 | `tag` | word isn't a known 4CC/printable string as-is, but is one reversed | yes (HIGH) |
| 2 | `ptr` | word isn't in a known guest range as-is, but is one reversed | yes (HIGH) |
| 3 | `run` | ≥2 consecutive words each individually flagged (the vperm/`ev_mixed` signature — a whole vector register's worth of words came out reversed) | yes (HIGH) |
| 4 | `struct` | a `--struct`-named offset that cannot legitimately be zero reads as zero | no (informational; zero has many innocent explanations) |

Known ranges (from [`ADDRESS-CODEX.md`](../../docs/newworld-boot/ADDRESS-CODEX.md)): ROM
`0x5000_0000`-`0x5040_0000`, CFM/heap RAM `0x1000_0000`-`0x1800_0000`, low-mem `0x0`-`0x4000`,
and DR arena `0x6800_0000`+. Known tags are `pwpc`, `Joy!`, `ptch`, `ndrv`, `ncod`, `tbxi`, `MRST`,
`peff`, and `cfrg`; add new cases to `KNOWN_TAGS`.

## Exit codes

- `0` — clean, no signature fired (safe to use as a script gate)
- `1` — at least one HIGH-confidence signature (`tag`/`ptr`/`run`) fired
- `2` — usage or parse error (bad `--base`, unreadable `--in`, or no recognizable input cells)

## Where this plugs in

See DIAGNOSTICS' corruption-first playbook for the sequence from `NS_M18_PAGED_READ` through this
scanner, an oracle read of the same region, `NS_JIT_WATCH_ADDR`, and `NS_JIT_INTERP_RANGE`, which turns
"X never happens" into a corruption-versus-absence verdict.
