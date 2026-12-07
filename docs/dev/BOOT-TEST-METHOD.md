# Boot Test Methodology

JIT-specific interpretation not owned elsewhere:

- [`SheepShaver/tools/README-slots.md`](../../SheepShaver/tools/README-slots.md) owns launch profiles,
  private media, logs, ports, stopping, and cleanup.
- [`HOW-WE-WORK.md`](HOW-WE-WORK.md) owns PASS/FAIL/INCONCLUSIVE, liveness controls, and
  claim records. A screen state or heartbeat alone is not a verdict.
- [`SheepShaver/docs/DIAGNOSTICS.md`](../../SheepShaver/docs/DIAGNOSTICS.md) owns current probes and
  their blind spots.

## Heartbeat format

Heartbeats use:
`[JIT <time>] blocks=N pc=X | jNK=N jDR=N jRAM=N jOTH=N | iNK=N iDR=N iRAM=N iOTH=N | j2i=N i2j=N`

- **jNK frozen:** NanoKernel inactive, likely interrupt routing.
- **jDR frozen:** 68k emulator inactive.
- **jRAM growing alone:** tight RAM-resident Mac OS loop.
- **high j2i:** possible excess JIT-to-interpreter transitions or flag-sync trouble.

## Binary Search Debugging (NS_JIT_INTERP_RANGE)

Use `NS_JIT_INTERP_RANGE` to bisect a JIT crash. Blocks starting in its guest-code
range stay in interpreter mode.

### Usage Example
```bash
# Force the interpreter for guest PCs in [0x10650000, 0x10700000)
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label interp-range \
  --env 'NS_JIT_INTERP_RANGE=10650000-10700000'
```

- **Format:** `NS_JIT_INTERP_RANGE=<lo_hex>-<hi_hex>[,<lo_hex>-<hi_hex>...]` supports up to four half-open ranges. One range remains valid.
- The JIT logs one admission per range. A malformed or over-cap list is rejected with `none applied`; do not rely on a run missing any requested admission.
