# Default-off bank-checkpoint component

> **Doc status (2026-10-31): CURRENT.** This is S2 of [#2681](https://github.com/khawkins98/NewSheep/issues/2681), used by the accepted wire. The runtime statements below marked UNMEASURED predate the S3-S5 acceptance on universal 9.2.2 x v02.28 x hybrid (VM declined) x installed golden clones ([NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md#retained-s3-s5-acceptance-2026-10-31)). Restart through the app has since been exercised by [#2759](https://github.com/khawkins98/NewSheep/issues/2759) and the golden journey; other arms remain UNMEASURED. Overview: [native NVRAM entry doc](NVRAM.md).

Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). Ken chose bank-checkpoint durability on 2026-10-30; see the
[design decision](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md#bank-checkpoint-route-decision-2026-10-30).
The [default-off composition](NVRAM-NATIVE-WIRE.md) supplies its explicit runtime
start/bind caller. This component itself adds no native plugin,
OF carrier, guest state, initial bank bytes or environment variable. Live
v02.28 hybrid plugin traffic, service lifetime, mapping permissions, guest flush,
Appearance and product persistence remain UNMEASURED.

`BankCheckpoint` borrows an initialized, valid `DurableFlash` native owner and
selects a one-way policy excluding its firmware and per-operation transaction
APIs. Micron operations complete as `volatile_memory`: status is synchronous,
but does not assert Store durability. The model remains authoritative; immutable
worker snapshots are transport only. No new image is formatted by this path.

A dirty return to array mode requests persistence. The exact v02.28 decode writes
`ff` at +58c after erase, +684 after programming, and +6bc on a program failure;
verification and RAM bank switching happen later. This is deliberately a
checkpoint trigger, not a successful guest-flush marker. A dedicated worker
captures completed bank bytes/generation under a short mutex, releases it, then
validates at least one bank and calls the existing context-bound Store. Dirty
requests may coalesce into a newer completed snapshot. Only Store success
advances the durable generation. Store failure or (by default) two invalid banks latch non-durable state
and wake any drain; no further Store transaction is attempted. Genuine in-memory
chip reads/writes continue in volatile mode; clean exit/Restart refuses. A crash can lose volatile
operations after the latest completed checkpoint. It cannot make a partial Store
file an acknowledged durable image.

`flush` freezes new callbacks and drains through the latest completed generation;
`close` also joins the worker on failure. Device callbacks allocate nothing, do
no I/O, and never wait for the worker. The worker never holds a model/MMIO lock
across I/O. Lifecycle callers must stop CPU/device users before draining or
teardown; no guest access may occur while a caller holds the component mutex.

The optional `bind_wave1` contract borrows the actual mapped RW 16 MiB WAVE1
allocation. It validates page isolation and existing ownership, protects only
`[ff004000,ff008000)`, registers a sparse MMIO region and activates the bus.
The two 8 KiB banks exactly share one aligned 16 KiB host page. Neighboring
WAVE1 protection/bytes are preserved. This is declared virtual EA wiring, not
historical board decoding or proof of a live BAT/PTE/DR context. Raw host pointers
into the carve fault; cached alternate mappings are not qualified by this API.
Only byte writes and aligned byte/halfword/word/doubleword reads are supported;
word writes refuse before effects. Bus callbacks abort on refusal because they
cannot report retryable success after possible effects.

The global lifecycle hook is inert unless explicitly bound. `Quit` drains after
CPU unwind, before teardown; a failed drain prints an error and suppresses clean
exit/75. While bound, the advanced same-process Restart option uses the supported
process-relaunch path after a successful drain, since a closed/frozen device must
not resume. Failure reports exit 70. Teardown requires this component's bus entry
to be last; it removes only that entry and restores the borrowed page RW. Failed
restoration is fatal before freeing backing. No guest may resume after removal;
LIFO removal avoids moving other devices' mutexes or changing their identities.
These hooks are compiled but actual runtime lifecycle outcomes remain UNMEASURED.

`test_nvram_bank_checkpoint` uses the actual Store/model/worker, native-command
bank construction, vm.hpp scalar MMIO functions and synthetic Mach thread state.
It checks byte/word reads, byte writes and word-write refusal, bank edges,
neighboring page bytes, range ownership outside the carve, actual close/reopen,
failure latching with continued volatile read/write, and crash injection before write/sync/rename/directory-sync.
The independently retained source-derived client and device tests remain
separate. No test executes the actual guest plugin, a CPU mapping, JIT emission,
Mach exception delivery/backpatching, host helper census or a packaged Restart.


The explicit [erased-genesis diagnostic](NVRAM-NATIVE-WIRE.md#erased-genesis-diagnostic)
settles an invalid candidate without committing it or permanently faulting the
worker. Its settled counter is separate from durable generation. A later valid
candidate can commit; a final volatile gap makes drain fail. Default policy and
the rule protecting a prior durable pair from two invalid banks are unchanged.
