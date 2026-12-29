# QuickDraw 2D Acceleration Equivalence Probe (`QdAccelProbe`)

Standalone PowerPC Retro68 equivalence probe for SheepStation Display Phase 3
bounded 2D QuickDraw acceleration (`SheepShaver/e2e/run_qd_accel_suite.py`).

## Build

From `SheepShaver/`:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/qd-accel-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/qd-accel-probe:/src:ro" \
  -v "$PWD/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
  -v "$PWD/build/qd-accel-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

## Contract

- Opens a `512x340` 32-bit color window at `{top=52, left=48, bottom=392, right=560}`
  (fitting wholly inside `640x480`, `800x600`, and `1024x768` desktops below the
  menu bar and above the Control Strip) with an untouched 16-pixel outer guard
  ring (`26,240` guard pixels checked after every sub-suite and at completion).
- Optionally validates `Devices:device-tree:pci:video` NameRegistry identity and
  `SheepStation,display-caps` feature bits against `TestOut:qd_accel_expect.txt`
  (`standard`, `sheepstation_off`, `sheepstation_on`).
- Parks with window title `"QD Accel Ready"` until the host observes `[APP]`
  foreground ownership and sends `'g'`, executes 10 deterministic sub-suites
  (solid large/sub-threshold fills, 4-edge + non-rectangular `RgnHandle` clips,
  odd pixel widths + 2-byte-aligned non-multiple-of-4 `rowBytes` `134`/`310`,
  all 9 bidirectional overlap vectors on screen and offscreen RAM, `CopyMask` +
  `maskRgn` + non-solid patterns, unsupported transfer modes + `InvertRect` +
  scaled `CopyBits`, multi-page `320x260` 32-bit + 16-bit + 8-bit `GWorld`s across
  all `RAM<->Screen` and `RAM->RAM` directions, `8x4` boundary geometry, exact
  `63`/`64`/`65`-pixel solid-fill and simple-`srcCopy` threshold checks, and
  32-bit/16-bit colored `srcXor`/`notSrcXor` 1st-draw + 2nd-draw restoration +
  clipped-edge + border checks with a clipped pattern fill), records per-suite
  and final `rgb24` + `raw32` 64-bit FNV-1a digests plus a 1-pixel RGB and
  pad-byte mismatch negative control (`PASS NEG_CONTROL`) to
  `TestOut:qd_accel_probe.txt`, transitions title to `"QD Accel Done"`, awaits
  `'q'`, and exits cleanly to Finder.
- After the 32-bit digests, suite 11 switches the screen to Thousands and logs a raw 16-bit digest
  after fills, overlapping copies, offscreen copies, colorized copies and other modes
  (`DEPTH16_STEP`, `DEPTH16_DIGEST`), then restores Millions. Those lines must match the
  unaccelerated arm. Host 16-bit drawing is on by default; set
  `NS_SHEEPSTATION_DISPLAY_ACCEL_16BIT=0` to compare without it.
