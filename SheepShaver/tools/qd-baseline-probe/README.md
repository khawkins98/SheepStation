# QuickDraw Baseline Probe (`QdBaselineProbe`)

Standalone PowerPC Retro68 application for Phase 0 matched display controls
(`SheepShaver/e2e/run_display_baseline.py`).

Kept separate from `SheepShaver/tools/guest-testbench/` so display baseline
campaigns can build `QdBaselineProbe.bin` independently with the pinned
`RETRO68_IMAGE` container.

## Build

From `SheepShaver/`:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/qd-baseline-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/qd-baseline-probe:/src:ro" \
  -v "$PWD/tools/guest-tools-launcher:/guest-tools-launcher:ro" \
  -v "$PWD/build/qd-baseline-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

## Contract

- Opens a `576x360` color window at `{top=44, left=32, bottom=404, right=608}`,
  which fits wholly inside both `640x480` and `1024x768` desktops below the
  menu bar and above the Control Strip without right-edge clipping.
- Logs active `GetMainDevice()` `depth`, `mode`, `rowBytes`, `baseAddr`, and
  `gdRefNum` to `TestOut:qd_baseline.txt`.
- Runs a mandatory 1-pixel negative control (`PASS NEG_CONTROL`), verifies an
  untouched 16-pixel magenta outer guard ring after every batch, and parks in
  `WaitNextEvent` with window title `"QD Baseline Ready"` until the host
  observes foreground `[APP]` ownership, opens its phase counters, and sends
  `'g'`.
- Runs 4 batches of 512 opaque solid `PaintRect` pairs (`4,096` fills) and 4
  batches of 256 overlapping screen-to-screen `CopyBits` operations (`1,024`
  blits + `2,048` setup fills) using pre-commit interrupted-journal sentinels,
  commits `SUMMARY`, sets window title `"QD Baseline Done"` while idling in
  `WaitNextEvent` until the host closes its phase counters and sends `'q'`,
  logs `PASS HANDSHAKE start=g done=title quit=q`, and exits cleanly to Finder.
