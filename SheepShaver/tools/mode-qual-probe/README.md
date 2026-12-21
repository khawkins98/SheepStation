# ModeQualProbe

`ModeQualProbe` is a standalone Retro68 PowerPC Classic Mac OS application for
Phase 2 SheepStation Display mode catalogue and transactional mode-switch
qualification (`SheepShaver/e2e/run_display_mode_matrix.py`).

## What It Verifies In-Guest

1. **NameRegistry display node audit (`NODE_AUDIT`):** inspects
   `Devices:device-tree:pci:video` via `NameRegistryLib` for `model`,
   `compatible`, `SheepStation,display-caps` (`magic=0x53534443`,
   `version=0x00010000`, `features=0x00000003` when `accel=off`), PCI
   `1234:1111`, BAR0 `0x81000000` (16 MiB), and BAR1 `0x82000000` (4 KiB).
2. **Driver mode and depth catalogue audit (`CATALOGUE_AUDIT`):** walks
   `cscGetNextResolution` and `cscGetVideoParameters` across every advertised
   `(displayModeID, depthMode)` pair, asserting `vpRowBytes <= 0x3fff` (14-bit
   QuickDraw `PixMap.rowBytes` pitch ceiling) and
   `vpRowBytes * height <= 0x01000000` (16 MiB BAR0 aperture), plus explicit
   `paramErr` refusal on over-limit `3840x2160x32` (`0x90` / `0x85`).
3. **Live `GetMainDevice()` + `PixMap` + BAR0 pixel verification (`MODE_SAMPLE`):**
   records `gdRect`, `gdMode`, `PixMap.baseAddr`, `PixMap.rowBytes & 0x3fff`,
   `PixMap.bounds`, `PixMap.pixelSize`, and `cscGetCurMode`, draws a 4-quadrant
   RGB color field with 4 corner hit-target boxes, and verifies both QuickDraw
   `GetCPixel` (with a 1-pixel negative control) and raw BAR0 bytes at the
   active stride.
4. **Depths (`8/16/32-bit`), 8-bit CLUT palette, and gamma ramp:** switches
   depths via `HasDepth` / `SetDepth`, verifies `cscSetEntries` /
   `cscGetEntries` in 8-bit indexed mode (and `statusErr` in 16-bit direct
   mode), and tests custom `cscSetGamma` / `cscGetGamma` ramps with linear
   restore.
5. **Interactive 4-corner pointer hit targets (`HIT_TARGET`):** verifies real
   `mouseDown` `EventRecord.where` and `GetMouse()` coordinates inside all 4
   relocated corner targets after mode changes.

## Build (Pinned Retro68 Container)

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p SheepShaver/build/mode-qual-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/SheepShaver/tools/mode-qual-probe:/src:ro" \
  -v "$PWD/SheepShaver/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
  -v "$PWD/SheepShaver/build/mode-qual-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```
