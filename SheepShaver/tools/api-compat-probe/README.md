# `ApiCompatProbe`: portable Mac OS 9 API compatibility probe

Issue [#205](https://github.com/khawkins98/NewSheep/issues/205) Section 9 Workstream A pilot. It
covers Anchor B in
[`NATIVE-SERVICES-ARCHITECTURE.md`](../../../docs/dev/NATIVE-SERVICES-ARCHITECTURE.md#anchor-b-clipped-offscreen-quickdraw-srccopy-with-padded-rows-rowbytes--width4-first-joint-review-target):
a clipped offscreen QuickDraw `srcCopy` into a 32-bit `PixMap` with padded rows.
`SheepShaver/tools/api-compat/` compares the probe's captures.

## Portability contract

The **same binary** must run unmodified on a physical PowerPC Mac with Mac OS 9.2.2 and inside
SheepStation. To keep that true, `api_compat_probe.c`:

- uses only documented Toolbox, QuickDraw, File Manager, Gestalt, Process Manager and Name Registry
  (`NameRegistryLib`) calls;
- includes nothing from `guest-tools-launcher/` or the testbench headers, which carry the
  `0xfe67` EmulOp stub;
- reads no SheepStation low-memory signature (`0x2860`/`0x2864`);
- contains no inline assembly.

`SheepShaver/tools/tests/test_api_compat.py` enforces this with a static audit of every source
in this directory, and a positive control proves the audit catches planted tokens. When a build is
present, the same test also checks that the binary's PEF data fork lacks the testbench EmulOp stub.

## What it does

The probe creates a `112x64` 32-bit source `GWorld` filled from seed `0x5EED0205`. For each of
three cases it does the following:

1. Fills the destination `GWorld` buffer with a position-dependent sentinel byte pattern.
2. Overrides the `PixMap` `rowBytes` and `bounds` to the case layout.
3. Calls `ClipRect` and then `CopyBits(..., srcCopy, NULL)`.

| Case | Width x height | `rowBytes` | Padding | Clip `{t,l,b,r}` | `dstRect` |
|---|---|---|---|---|---|
| `aligned` | 80 x 40 | 336 (multiple of 4) | 16 B | `8,8,32,72` (8-px edges) | `4,4,36,76` |
| `unaligned` | 77 x 41 | 314 (2 mod 4) | 6 B | `5,3,37,71` (odd edges) | `1,1,40,76` |
| `clip_edge` | 96 x 48 | 400 | 16 B | `7,13,41,85` (odd edges) | `0,0,48,96` (whole `PixMap`) |

Each region of the destination gets its own SHA-256 digest:

- the destination ROI (clip ∩ `dstRect`);
- the untouched row-padding bytes;
- the border-guard pixels outside the ROI;
- a 64-byte tail guard.

The probe also counts bytes that differ from its built-in model, and it writes a hex dump of every
row so that the host can recompute every digest. Output goes to `api_compat_probe.txt` on a volume
named `TestOut` when one is mounted, and beside the application otherwise.

Mandatory provenance fields are `probe_id`, `probe_sha256` (SHA-256 of the probe's own data fork,
read through the File Manager), `input_seed`, `gestalt_machine`, `os_version`, `rom_version`,
`vm_state`, `extensions` (count and digest of the Extensions folder catalog), and
`display_pixel_format`. The probe also records `active_route` with `route_basis`, and per case
`qd_error` plus the digests.

`active_route` comes only from the public Name Registry:

- `SheepStation,display-caps` with acceleration bits (`0x18`) set gives `sheepstation-accelerated`;
  without them, `sheepstation-guest-fallback`.
- Model `NewSheep Virtual Display` (Standard Display) gives `sheepstation-guest-fallback`.
- Anything else gives `hardware-ppc-922`.

The host accepts a hardware reference only with an operator attestation, so the label alone never
makes a capture a reference.

After writing, the probe shows a window titled `API Compat Done` (or `API Compat Fail`). It quits on
any key or click, or after 30 seconds.

## Build

From `SheepShaver/`, with the pinned Retro68 image:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/api-compat-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/api-compat-probe:/src:ro" \
  -v "$PWD/build/api-compat-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

The output is `build/api-compat-probe/ApiCompatProbe.bin` (MacBinary). The live runner is
`SheepShaver/tools/api-compat/run_live_922.py`; [`../api-compat/README.md`](../api-compat/README.md)
documents it.
