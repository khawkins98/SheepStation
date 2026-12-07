# Parameterized guest RAM integrity probe

One guest-native application and one receipt contract serve multiple capacities.
This is a test instrument, not product admission or a complete physical-RAM test.
The current staged receipt is `RAMPROBEv3`; input remains `RAMINPUTv2`.
The [period RAM record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-17-PERIOD-RAM.md) owns current
qualification and limits. The older [512 MiB probe](../newworld-ram512/README.md)
and its original receipts remain unchanged.

## Input and acceptance

Place an ordinary sibling file named `RAM Probe Input` beside `RAMProbe`:

```text
RAMINPUTv2 nonce=0123456789abcdef physical=08000000 bytes=67108864 min_end=04000000
```

Supply a fresh 16-hex nonce for each actual attempt. The line ends with exactly
one LF, CR or CRLF; fields have the shown order and canonical formatting. The
input defines expected physical capacity, allocation bytes and a minimum logical
end address that must be strictly exceeded. `receipt.Contract` validates and
renders the same contract. These inputs describe an intended workload; they do
not supply guest memory, a PageMap or a completion value.

After validating complete input and matching Gestalt physical RAM, every capacity
and control arm cooperatively stages before allocation for at least 300 guest
ticks. It calls `WaitNextEvent(0, &event, 1, NULL)` and uses unsigned `UInt32`
TickCount subtraction across wrap. `staged_ticks` records actual elapsed ticks,
including overshoot. This is a phase witness, not an operation timing or speed
measurement. Invalid input or failed/mismatched Gestalt never enters staging and
leaves the field at 0. If staging ran before a later allocation/verification failure,
the FAIL receipt preserves its genuine elapsed value; phase completion does not
make the failed operation successful.

The phase addresses an observed liveness gap: a fresh 16 MiB PASS receipt persisted
while 70 complete host censuses missed the probe's APPL lifetime. Staging gives
the Process Manager a shared cooperative observation window; it does not
guarantee host observation. Missing process presence remains red. Host 100 s probe
deadline, census/receipt/shutdown checks and allocation sizes remain unchanged;
there is no adaptive shrinking, extra automatic Open or timeout extension.

The application then checks allocation/error/size/range, writes
every word with nonce/index mixing, reverse-verifies every word, and checks
disposal. It emits `RAM Probe Receipt` with the full prepared contract, observed
span/counts, mismatches and digests. The v3 parser requires `staged_ticks >= 300`
as well as independently prepared values and digest, refusing incomplete, duplicate, stale or contradictory
fields. A persistent receipt cannot attest to its own final close or application
return status. Authenticate APPL/NSHP process observation, two fresh complete
absence censuses with surviving Finder, authentic guest shutdown0 and exact
stopped private-volume custody separately. Never infer completion from a
background Finder transition.

Old `RAMPROBEv2` evidence remains historical under its original probe/parser
source pins; it cannot retroactively satisfy the new staging witness. This
parser refuses v2 rather than silently upgrading it. Historical 128 MiB acceptance
used the original v2 code/data `ddcce6c0c815351c4a803e9c4357e2be9c276b34ee859e6efd38858bc95b0f55`
and 80 MiB SIZE resource, two 64 MiB target spans and paired 256 controls.
The accepted 64 MiB v3 campaign instead uses code/data
`5195877afc861cb532fcf28c25283218456ba957afa07afc6031a6ad0f4b8511`
and 20 MiB resource `cd6eea2bf22e81c91eea2aff62d2415a540b8a01d1fea1b3671ff8af1786a23f`:
fresh C256/T64/C256/T64, 16 MiB each, actual staged ticks 300, complete presence
and two-absence witnesses, matching digests and authentic shutdowns. The v3
80 MiB variant built successfully but does not replace the historical v2 128 MiB
runtime record. See the qualification owner for exact sources and audits.

The added native host shim controls compile the actual C staging helper and the
actual parsed-input/Gestalt-to-preallocation source path against inert TickCount,
WaitNextEvent and Gestalt stubs. They exercise normal/wrapping ticks, actual
overshoot, WNE mask/sleep/null-region arguments and no stage on invalid input or
Gestalt mismatch. Constant-elapsed, zero-sleep and bypassed-input mutants must
fail. These are host controls, not a guest build or process-presence guarantee;
they do not replace a guest SDK build or live qualification. All eight host
native/parser controls and both 80/20 MiB SDK builds passed at source `5adffa6`;
this is neither a performance comparison nor a general process-presence guarantee.

## Build

Build with the pinned toolchain below. Build outputs and proprietary SDK
contents are not committed:

```sh
docker run --rm --network none \
  -v "$PWD/tools/experimental/newworld-ram/guest:/src" -w /src \
  ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b \
  sh -lc 'cmake -S . -B build/128 -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake -DCMAKE_BUILD_TYPE=Release -DRAM_PROBE_PREFERRED_MIB=80 -DRAM_PROBE_MINIMUM_MIB=80 && cmake --build build/128'
```

For the 64 MiB campaign, use a separate `build/64` directory and both SIZE values
20. The generated resource wrapper includes one resource source; changing heaps
does not change application code. Inspect actual SIZE preferred/minimum values
and hash both forks before preparing media. Require identical code/data across
variants and exact 80/80 MiB or 20/20 MiB heaps, with APPL/NSHP identity.

Build the independent native-host digest program without reading guest RAM or a
receipt:

```sh
cc -std=c99 -O2 -Wall -Wextra -Werror \
  tools/experimental/newworld-ram/guest/expected_hash.c -o /path/to/owned/expected_hash
/path/to/owned/expected_hash FRESH_NONCE DECIMAL_ALLOCATION_BYTES
python3 -m unittest -v tools.test_ram_probe_receipt
```

Placeholder nonce/output paths above identify caller-owned inputs; do not reuse
the example nonce for acceptance. The qualification record owns actual execution
results; a recipe is not a passing run.

## Workload parameters and media

Registered workload contracts; see the [qualification record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-17-PERIOD-RAM.md)
for actual acceptance and artifact versions:

| Campaign | Expected physical RAM | Allocation | Required end | SIZE heap |
|---|---:|---:|---:|---:|
| 128 MiB | `08000000` | 64 MiB | greater than `04000000` | 80 MiB |
| 64 MiB | `04000000` | 16 MiB | greater than `02000000` | 20 MiB |

Interleaved 256 MiB controls keep the paired allocation, minimum end and heap;
only expected capacity and fresh nonce change. The original 64 MiB trial
refused the 32 MiB application partition before allocation (32,909 KiB needed,
24,352 KiB available). Its separately registered 16/20 MiB replacement reduces
declared coverage; it is not a retroactive pass of the original contract.
Any further refusal stays red and requires analysis, not automatic shrinking.

Prepare fresh ordinary HFS data media containing the app and input, with no old
receipt. Graft it into a private installed-system copy using the maintained APM
adapter. Never boot or modify the shared source. Require a positively mounted
VCB and the exact foreground-qualified Finder volume window before one app Open.
Do not type into the desktop hoping a missing volume was selected: historical
attempts opened registration instead. Inspect forks/catalogs only after the
owned guest and writable-media custody have ended. Claim the tested span, not
unallocated/reserved memory or performance.
