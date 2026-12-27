# `AnchorBContractProbe`: live 9.2.2 Anchor B admission and fallback probe

Issue [#205](https://github.com/khawkins98/SheepStation/issues/205) Section 9 Anchor B live
verification probe. Uses only documented Mac OS 9 QuickDraw and Toolbox calls (`Multiverse.h`),
with zero testbench headers, zero emulator opcodes, and zero host-signature probes.

## What it measures

1. **Direct offscreen `srcCopy` admission (`offscreen_only` mode):** runs `ApiCompatProbe`'s exact
   three clipped offscreen 32-bit `srcCopy` cases (`aligned`, `unaligned` `rowBytes=314`,
   `clip_edge`) for 200 iterations (600 calls, 1,232,000 pixels) so `[SHEEPSTATION-QD2D]` deltas
   unambiguously isolate admission of the probe's own offscreen `CopyBits` calls from boot-wide
   Finder traffic.
2. **Unsupported inputs and no-duplication (`full` mode):** adds a 100-iteration on-screen
   RAM->BAR0 `CopyBits` burst plus non-idempotent `srcXor` (mode 2; running 0x or 2x fails
   loudly), `7x7=49 px` (`< 64 px`), and non-rectangular oval `RgnHandle` clip cases, verified
   across `accel_off`, `accel_on_full`, `fallback_hook` (Stage-1 pre-write decline), and
   `fallback_draw` (Stage-2 post-commitment resident PPC recovery).

## Build

From `SheepShaver/`, with the pinned Retro68 image:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/api-compat-admission-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/api-compat-admission-probe:/src:ro" \
  -v "$PWD/build/api-compat-admission-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

Live runner: `SheepShaver/tools/api-compat/run_anchor_b_contracts_922.py`.
