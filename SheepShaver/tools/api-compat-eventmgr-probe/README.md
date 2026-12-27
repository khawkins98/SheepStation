# `ApiCompatEventMgrProbe`: portable Mac OS 9 Event Manager compatibility probe

Issue [#205](https://github.com/khawkins98/NewSheep/issues/205) Section 9A Event Manager ordering
compatibility pilot. This trap-free Retro68 guest probe captures deterministic Mac OS 9 Event
Manager behavior for comparison by [`SheepShaver/tools/api-compat/`](../api-compat/README.md)
under probe ID `evt-mgr-ordering-mask-v1`.

## Portability contract

The **same binary** must run unmodified on a physical PowerPC Mac with Mac OS 9.2.2 and inside
SheepStation. To keep that true, `api_compat_eventmgr_probe.c`:

- uses only documented Toolbox, Event Manager, File Manager, Gestalt, Process Manager and Name
  Registry (`NameRegistryLib`) calls (`Multiverse.h` + standard C headers);
- includes nothing from `guest-tools-launcher/` or any testbench header;
- reads no host low-memory signature;
- contains no inline assembly.

`SheepShaver/tools/tests/test_api_compat_eventmgr.py` enforces this with a static audit of every
source in this directory, plus positive controls proving the audit catches planted traps. When a
build is present, the same test checks that the binary's PEF data fork carries no testbench stub.

## What it tests

All four cases use purely synthetic events posted inside the guest with zero host-injected timing
races and zero wall-clock duration assertions (`ticks_start`, `ticks_end`, `case.*.elapsed_ticks`,
and `case.*.qel*_addr` are strictly allowlisted):

1. **`fifo_peek_dequeue`:** Calls `SetEventMask(everyEvent)` and `FlushEvents(everyEvent, 0)`,
   verifies an empty queue via `EventAvail`, posts five distinct synthetic events via `PostEvent`
   and `PPostEvent` (`keyDown`, `keyUp`, `autoKey`, `app1Evt`, `app2Evt`), verifies `EventAvail`
   peeks twice without removing the head event, and verifies `GetNextEvent` removes all five in
   exact FIFO order matching every pre-dequeue `EventAvail` peek.
2. **`mask_filtering`:** Posts five interleaved events (`keyDown`, `app1Evt`, `keyUp`, `app2Evt`,
   `keyDown`), peeks `app2Mask` without removing, selectively dequeues `app1Mask`, verifies no
   second `app1Evt` remains, then dequeues `keyUpMask`, `app2Mask`, `keyDownMask`, and
   `everyEvent`, proving masked-out events remain queued and dequeue afterward in order.
3. **`modifier_and_flush_stop`:** Posts five events via `PPostEvent` with explicit deterministic
   `evtQModifiers` masks (`shiftKey`, `optionKey`, `cmdKey`, `ControlKey`, `btnState`), runs
   `FlushEvents(everyEvent, app1Mask)` to prove `stopMask` halts flushing at the first matching
   event and leaves it plus all subsequent events intact with exact preserved modifiers, then
   exercises selective `FlushEvents(keyDownMask, 0)` across a four-event queue.
4. **`mask_oserr`:** Restricts the system event mask via `SetEventMask` to exclude `app1Mask` and
   `keyUpMask`, verifies `PostEvent(app1Evt, ...)` and `PPostEvent(keyUp, ...)` return
   `evtNotEnb` (`1`) while allowed event types succeed (`0`) and dequeue cleanly, then restores
   `SetEventMask(everyEvent)` and verifies both previously blocked types post (`0`) and dequeue in
   FIFO order.

Every observed dequeue and blocked `OSErr` is also recorded in a canonical 21-slot (336-byte)
big-endian transcript surrounded by 64-byte head and tail sentinel guards, with guest-computed
SHA-256 digests and raw hex dumps so the host comparator verifies every byte independently.

Output goes to `api_compat_probe.txt` on a volume named `TestOut` when mounted, otherwise beside
the application. After writing, the probe shows a window titled `API EventMgr Done` (or
`API EventMgr Fail`) and exits on any key or click, or after 30 seconds.

## Route classification

SheepStation has no host-native Event Manager replacement path today; Mac OS 9.2.2 runs stock Event
Manager in the guest. When public Name Registry video properties identify SheepStation, the probe
reports `active_route=sheepstation-guest-fallback` (`route_basis=nr-guest-event-manager:stock`).
Otherwise it reports `hardware-ppc-922`. The host comparator requires an operator attestation for
`hardware-ppc-922`, and keeps both `hardware-ppc-922` and `sheepstation-accelerated` explicitly
`UNMEASURED` until real captures exist.

## Build

From `SheepShaver/`, with the pinned Retro68 image:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/api-compat-eventmgr-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/api-compat-eventmgr-probe:/src:ro" \
  -v "$PWD/build/api-compat-eventmgr-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

The output is `build/api-compat-eventmgr-probe/ApiCompatEventMgrProbe.bin` (MacBinary). Never
commit built binaries.
