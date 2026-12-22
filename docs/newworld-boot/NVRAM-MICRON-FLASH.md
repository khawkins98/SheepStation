# Selected virtual Micron flash model

> **Doc status (2026-10-31): CURRENT.** The accepted wire uses this chip model; [NVRAM-BANK-CHECKPOINT](NVRAM-BANK-CHECKPOINT.md) owns its CPU mapping. Overview: [native NVRAM entry doc](NVRAM.md).

**Implemented isolated chip-relative model; no CPU mapping or guest integration.**
Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). The [NVRAM design](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md) owns integration
and product acceptance. This module selects a NewSheep virtual **MT28F008B3,
bottom boot, x8**, using Micron revision E. It does not claim the historical
Sawtooth installed part, package, speed grade, wiring or silicon revision.

## Source and scope

Tier 2 independent implementation from the Micron-authored
[MT28F008B3/MT28F800B3 datasheet](https://media.digikey.com/pdf/Data%20Sheets/Micron%20Technology%20Inc%20PDFs/MT28F%28008%2C800%29B3.pdf),
Q10.fm Rev.E 6/04 EN, document 09005aef81136a91, SHA256
`78b5a52b5ab9a18a9515f6a21b17fe0a34acc3a2bb783e4c6cb0850a657fffb0`.
Figure 3, tables 3-7 and printed pages 7-14 own the modeled contract. No donor
implementation or proprietary bytes are copied. No Sharp/AMD or x16 behavior
is imported into the selected x8 model.

[nvram_micron_flash.h](../../SheepShaver/src/include/nvram_micron_flash.h) and
[nvram_micron_flash.cpp](../../SheepShaver/src/machine/nvram_micron_flash.cpp)
require a caller-supplied **complete 1 MiB image**. A wrong size throws
`std::invalid_argument`. There is no default-image constructor, Apple bank
validator, signature/checksum repair, partition template, factory colour or
initial ROM contents. Synthetic test arrays are not guest initialization.

The bottom layout has one protected 16 KiB boot block, two 8 KiB parameter
blocks at chip offsets `0x4000` and `0x6000`, one 96 KiB block at `0x8000`, and
seven 128 KiB blocks from `0x20000`. Addresses are chip-relative byte offsets.
The API does not decode a physical aperture or assemble CPU words. No aliases,
MMIO registration, OF/NameRegistry properties, native callbacks, P1 production
layout, launcher defaults or installed applications are changed.

## Command contract and explicit virtual choices

One chip owns array, identification and status modes for both parameter blocks.
Identify returns manufacturer `89` at even offsets and bottom-boot device `99`
at odd offsets. READ ARRAY `ff`, READ STATUS `70`, CLEAR STATUS `50`, program
setup `40`/`10`, erase setup/confirm `20,d0` and erase suspend/resume `b0,d0`
are supported. The setup address does not select the destination; the second
cycle supplies the byte or block. A program data byte `ff` is the specified
null WRITE, not a reset pin or a request to restore cleared bits.

Byte programming only clears bits. Erase sets the entire selected physical block
to ones and preserves other blocks. Both operations expose chip-wide status;
polling parameter A while operating on B works without an explicit `70`.
Error bits persist through READ ARRAY and later operations until clear/reset;
latched VPP error inhibits new operations. Invalid erase confirmation sets both
write/erase errors. Reserved commands and reads between setup cycles return
`unsupported` without inventing a successful device response. Range refusals
leave output and state untouched.

The following are **declared virtual policies**, not measured silicon fidelity:

- Valid supply by default, boot protection locked. `set_pins` abstracts VPP
  presence and boot unlock; values are sampled at operation admission. Invalid
  supply/boot protection refuses mutation and reports the corresponding
  operation error (plus VPP error for absent supply). No voltage waveforms,
  package-pin timing, A9 high-voltage ID entry or wear model is implemented.
- A requested zero-to-one program produces the bitwise-AND result and a write
  verification error. The exact analog failure process is not modeled.
- Operations have no internal timer. A pending operation stays busy until the
  owner explicitly completes it; no reads or elapsed host time auto-complete it.
  A later scheduler must declare virtual deadlines before guest integration.
- Before executor preparation, erase suspend is immediate at the serialized API
  boundary; it sets ready and suspend status, with no intermediate mutation. Suspended READ ARRAY allows
  only other blocks; target reads return `suspended`. Only array/status/resume
  commands are admitted while suspended. Completion and preparation refuse
  while suspended. Resume keeps the same token and returns to busy status.
  After preparation claims execution, a suspend request loses the race to
  completion: it leaves the chip busy, then normal completion reports ready.
  It never reports suspension while the executor can already publish bytes.
- A busy program ignores all commands; a busy erase accepts only suspend.
  In particular `ff` cannot abort either operation. `reset_pin` models a reset
  pulse/release, distinct from `ff` and from suspend.

## Completion, ownership and interruption

The caller serializes **all** methods; no internal locks, host I/O or waits exist.
`pending` supplies an immutable value describing one operation. Its token is
monotonic within this object, retained across suspend, invalidated by completion
or reset, and never reused after recovery. It is not a cross-process identity.
The owner must bind object lifetime/run identity and fence every executor before
reset, recovery or destruction; a stale worker must never publish bytes after
ownership has moved. Token checks alone cannot cancel external host I/O.

`prepare(token, replacement)` constructs a complete immutable candidate image
without changing chip bytes/status, and claims execution exactly once. Repeated
preparation refuses. It is serialized with all commands, including suspend.
This copying method belongs on a safe host executor outside MMIO/fault locks.
Completion before preparation refuses. `complete(token, durable)` is the executor's
assertion that that exact candidate has been durably acknowledged. The model
cannot prove a disk write happened. It then publishes the operation's byte/block
result and ready status. There is no direct command that produces this success.
`complete(..., failed)` means known non-publication: keep the previous completed
bytes and set the operation error. `indeterminate` quarantines the device.
No P1 store is called in this slice, and offline completion calls prove no host
durability. Actual storage failure mapping and asynchronous scheduling remain
integration work, including their effect on ROM polling deadlines.

Active reset, including suspended erase, invalidates the operation and
quarantines the chip. Commands/reads refuse until the owner fences outstanding
work and calls `recover` with an authoritative full image. Recovery is accepted
only in quarantine; no automatic recovery source is selected. The last completed
image is retained for evidence via `completed_image`, but is **not** returned as
valid interrupted silicon contents. That borrowed reference must not cross a
mutation or owner boundary. The model fabricates no exact corrupted bytes and
makes no sudden-power-loss fidelity claim. Idle reset clears status and returns
to array mode without changing bytes. Independent host-file validation remains
P1's responsibility; recovery never synthesizes guest validity.

## Tests and remaining dependencies

[test_nvram_micron_flash.cpp](../../SheepShaver/src/machine/tests/test_nvram_micron_flash.cpp)
uses asymmetric synthetic full images and a separately tabulated geometry
oracle. It checks actual complete backing images for all eleven block erasures,
bank-B operations polled/reset-to-array at A, old-bank preservation, IDs, range
and malformed-command refusals, sticky errors and clear, supply/protection,
null programming, zero-to-one failure, busy acknowledgments, stale tokens,
suspend/resume and reset/indeterminate recovery. It runs in machine `test` and
`check-portable`. No ROM execution, mapping, persistence or guest health is
established by those results.

A selected sourced chip contract suffices for this isolated model. A historical
BOM association is required only for a historical-fidelity claim. **G2 remains
required before mapping**, with actual native EA translation and independent
RAM/ROM/PIC ownership controls; matching chip offsets are not an address proof.
G1/C2 native discovery/lifetime and G5 OF/native coherence block publication and
integration, not chip-relative tests. The separate exact-ROM client fixture must
exercise this model in a subsequent claim; scripted callback passes are not that
test. Firmware projection, host layout admission, bounded VM identity, relaunch
ownership, authentic guest initialization/flush and full product journeys remain
unimplemented/unmeasured here. No blocked live operation is retried or delegated.
