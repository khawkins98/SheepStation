# `MixedModeLiveProbe`: live Mac OS 9.2.2 Mixed-Mode callback probe

Issue [#205](https://github.com/khawkins98/NewSheep/issues/205) Section 9 Anchor C live guest
probe, extending `#209`'s offline `run-mixedmode-contract.py` harness to a booted universal
Mac OS 9.2.2 (`v02.28`) guest.

## Clean-room contract

`mixedmode_live_probe.c` uses only documented Mac OS 9 Toolbox and Mixed Mode Manager interfaces
(`Multiverse.h`), plus the two PowerPC register reads (`mr %0, 2` and `mr %0, 1`) required to
observe `r2` (TOC) and `r1` (stack pointer) across `CallUniversalProc`. It includes no SheepStation
testbench headers, no `0xFExx` EmulOp opcodes, and no `0x2860`/`0x2864` host-signature checks.

## What it verifies

1. **`real_rd`**: compiler-emitted TVector (`rtoc != 0`) wrapped in a 2-argument `RoutineDescriptor`
   (`kTwoArgCProcInfo = 0x000003F1`, `kPowerPCISA`), checking callee `r2`, non-commutative
   `(0x13572468, 0x24681357)` argument order, return value, 16-byte-aligned callee stack pointer
   (`callee_r1 <= caller_r1`; Mac OS 9 tail-dispatches `kPowerPCISA` UPPs via `bctr`), and
   restored caller `r2` and `r1`.
2. **`synth_rd`**: guest-owned `PPCProcDescriptor` TVector carrying a distinct nonzero synthetic TOC
   (`0xCAFEBABE != caller_r2`) and verified `RoutineDescriptor` header (`goMixedModeTrap = 0xAAFE`,
   `version = 7`, `ISA = 1`, `procInfo = 0x000003F1`, `procDescriptor == &custom_tv`), checking
   callee `r2`, argument order, return value, 16-byte-aligned callee stack pointer, and restored
   caller `r2` and `r1`.
3. **`neg_toc`**: live negative control perturbing TVector `rtoc` to `0xCAFEBABF`, proving callee
   observes the TVector TOC and return value changes while caller `r2`/`r1` still restore.
4. **`neg_swap`**: live negative control swapping `(0x24681357, 0x13572468)`, proving non-commutative
   argument-order sensitivity.

## Build

From `SheepShaver/`, with the pinned Retro68 image:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/guest-mixedmode-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/guest-mixedmode-probe:/src:ro" \
  -v "$PWD/build/guest-mixedmode-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

The output is `build/guest-mixedmode-probe/MixedModeLiveProbe.bin`.

## Live 9.2.2 `v02.28` run

```sh
SheepShaver/tools/ns-boot-lock.sh shared --purpose "mixedmode live callback 922" -- \
  SheepShaver/e2e/.venv/bin/python SheepShaver/e2e/run_mixedmode_live_922.py --run-dir /path/to/private/run
```
