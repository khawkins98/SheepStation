# QuickDraw Patterned-Fill Measurement Probe (`QdPatternMeasure`)

Clean-room PowerPC Mac OS 9.2.2 QuickDraw patterned-fill measurement probe for
Issue #205 Section 4 (`SheepShaver/e2e/run_qd_pattern_measure_922.py`).

## Portability contract

`qd_pattern_measure.c` uses only `<Multiverse.h>`, `InterfaceLib` (`Microseconds`),
`NameRegistryLib`, and standard libc. It includes zero SheepStation testbench
headers, zero low-memory signatures, zero emulator opcodes, and zero inline
assembly, so the exact same PEF binary runs across `ACCEL=off`, `ACCEL=on`, and
`FALLBACK=hook`.

## Build

From `SheepShaver/`:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/qd-pattern-measure
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/qd-pattern-measure:/src:ro" \
  -v "$PWD/build/qd-pattern-measure:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

## Measured workload

Opens a `576x360` 32-bit window (`{44, 32, 404, 608}` inside `640x480`), paints
a 16-pixel sentinel outer guard ring (`28,928` guard pixels), runs a mandatory
1-pixel `NEG_CONTROL` check, and parks with title `"QD Pattern Ready"` until
the host snapshots startup counters and sends `'g'`.

Executes 17 deterministic cases x 5 repeats, timing each repeat with
`Microseconds()` and `TickCount()` and hashing every drawn window with 64-bit
FNV-1a (`rgb24` and `raw32`) while checking `guard_bad == 0`:

- Calibration: `noop_control`
- Solid `patCopy` controls: `tiny` (`7x7`), `small` (`16x16`), `medium`
  (`64x64`), `large` (`256x192`)
- 1-bit `Pattern` fills: `patCopy` (`tiny`, `small`, `medium`, `large`),
  `patOr` (`medium`), `patXor` (`medium`), `notPatCopy` (`medium`)
- Color `PixPat` fills: 32-bit 8x8 multi-color `patType=1` `patCopy`
  (`small`, `medium`, `large`), `patXor` (`medium`), and `MakeRGBPat`
  `patType=2` `patCopy` (`medium`)
