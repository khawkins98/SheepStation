# `GuestGestureProbe`: clean-room Mac OS 9 TrackTest-style input fixture

Tracker [#228](https://github.com/khawkins98/SheepStation/issues/228) / [#205](https://github.com/khawkins98/SheepStation/issues/205).
A portable Classic Mac OS 9 PowerPC application that measures interactive mouse gestures using
ordinary public Toolbox calls (`WaitNextEvent`, `StillDown`, `GetMouse`, `Button`, `TickCount`,
`MenuSelect`, `TrackControl`, `DragWindow`).

Concept inspired by Pit Forster's AppleBridge virtual mouse experiment:
https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/
No AppleBridge code, Guest Agent, or SheepStation testbench traps are used.

## Portability contract

`guest_gesture_probe.c`:
- uses only public `Multiverse.h` and standard C headers;
- contains zero SheepStation `0xfe67` EmulOp stubs, zero `guest-tools-launcher` includes,
  zero emulator low-memory signatures (`0x2860`/`0x2864`), and zero inline assembly;
- builds cleanly with `-Wall -Wextra -Werror` under the pinned Retro68 toolchain.

## Interactive regions (fits 640x480 and 800x600 screens)

Window content rect starts at global `(20, 44)`..`(620, 444)` (title bar at `y=25..44`):

- **Drawing pad:** global `(30, 54)`..`(490, 374)` (`460x320` pixels). Tracks `while (StillDown())`
  using `GetMouse()`, plots Bresenham strokes into an exact byte bitmap, computes the pad's
  `SHA-256`, exact pixel comparison against a known-good canonical 5-point reference bitmap
  (`REF sha256=... px=...`, `ref_match`, `symdiff`, `out1`, `out2`), pixel count, bounding box,
  per-corner minimum distance to the five canonical corners
  `(150,210), (225,275), (300,200), (375,275), (450,210)`, in-order corner hit counts, max
  polyline deviation, elapsed `TickCount()`, and final `Button()` state.
- **Held menu (`MenuSelect`):** `File` menu (`Clear Pad`, `Arm Stall Mode`, `Reset State`, `Quit`)
  and `Gesture` menu (`Action Alpha`, `Action Beta`, `Action Gamma`, `Action Delta`).
- **Scrollbar (`TrackControl`):** vertical `scrollBarProc` (`0..100`) at global `(502, 54)`..`(518, 374)`.
- **Draggable window & object:** real title bar `DragWindow` plus a `40x40` draggable square inside
  global `(528, 54)`..`(610, 284)`.
- **Ping box:** global `(528, 304)`..`(610, 354)` for post-gesture ordinary pointer click verification.
- **Stalled-polling mode:** armed via `File -> Arm Stall Mode` or key `s`. On the next pad
  `mouseDown`, stops polling `StillDown`/`WaitNextEvent` for 180 ticks (~3 s) and logs `STALL_BEGIN`
  and `STALL_END`.

Output is flushed to `TestOut:gesture_probe.txt` (or beside the app if `TestOut` is not mounted).
On startup, `INIT` records `direct_pointer_ext=0|1`, `applebridge_ext=0|1`, and
`guest_agent_ext=0|1` so runs with or without Guest Tools Direct Pointer are always scored
separately.

## Build

From `SheepShaver/`:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/guest-gesture-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/guest-gesture-probe:/src:ro" \
  -v "$PWD/build/guest-gesture-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

The built MacBinary is `build/guest-gesture-probe/GuestGestureProbe.bin` (never committed).
