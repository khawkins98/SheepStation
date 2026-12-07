# Pre-native virtual firmware transactions

> **Doc status (2026-10-31): CURRENT.** The accepted wire's OF write path uses this owner API through `OfNvramBridge`. "No OF/CPU wiring" below describes the module on its own, not the current route. Overview: [native NVRAM entry doc](NVRAM.md).

**Implemented offline owner API; no OF/CPU wiring or guest acceptance.** This
extends [DurableFlash](NVRAM-DURABLE-FLASH.md) with NewSheep virtual bank-update
policy 1. It is not a recovered historical Apple firmware implementation,
a factory formatter, or a completed repair of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681).

The same owner holds the POSIX Store, context digest and Micron model. There is
no second Store or independently persisted OF array. Existing native-only
`open_owned`, command preparation and durable completion retain their contract.
`open_firmware_owned` explicitly chooses a separate pre-native phase; it never
formats bytes or infers new-device authority from a missing file. Missing still
needs explicit caller-supplied initialization. A firmware open/initialization
requires a valid selected nonzero-generation bank; invalid loaded data is
preserved and refused, not repaired. Native-only mode continues to admit opaque
guest-invalid bytes under its existing contract.

## Pure candidate builder

`nvram_firmware_transaction.h/.cpp` consumes exactly two 8192-byte banks and one
bounded logical patch. It applies the pinned exact classic v02.28 outer-bank
validator/unsigned generation selection, with A winning ties. Signature, CHRP
checksum, Adler seed/domain and generation semantics come from
[CORE99-ROM-ALGORITHM.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CORE99-ROM-ALGORITHM.md); public Apple OS X's different
tie rule is not substituted. Requiring a nonzero valid selected bank is a
NewSheep admission policy. It does not turn a zero-generation image into a valid
factory state.

The declared virtual firmware policy:

1. Validate current authority before considering a no-op. Check offset/length
   without overflow. Zero-length and byte-identical requests produce unchanged
   candidates: no host commit, generation increment or bank flip.
2. Allow a full-bank patch if its first 32 metadata bytes remain unchanged.
   Refuse any changed metadata byte, rather than silently discarding requested
   bytes. Firmware owns metadata maintenance; guest payload remains exact.
3. For a changing patch, refuse selected generation `ffffffff`. Copy selected
   bank, apply patch, increment generation, recompute outer CHRP checksum and
   Adler, and replace only the inactive bank. Preserve the old active bank,
   metadata label/reserved fields and every other payload byte.
4. Do not validate or repair the complete inner CHRP partition chain. Trampoline
   writes its APL and remaining-free headers in separate OF calls. The first
   acknowledged write can leave an incomplete inner chain; it must still be
   durable as that actual transaction. A later call or authentic guest recovery
   is responsible for the remaining header.

The builder has no disk, chip commands, default image or guest access. It leaves
its output unchanged on refusal. It constructs no MacOS75/Appearance fields
itself. An invalid inactive bank with a valid active bank is an ordinary
interrupted-update shape: the next transaction can replace the inactive bank,
while preserving the valid active bytes. Both-invalid state cannot enter this
producer. Outer validity is not guest health.

## Explicit phases and acknowledgment

| Phase | Permitted operation and next state |
|---|---|
| `closed` | Explicit native-only or firmware open; never implicit recovery |
| `firmware` | Snapshot/prepare; a changing write enters `firmware_pending`; no-op stays ready |
| `firmware_pending` | One executor persists the exact ticket; snapshot/new prepare/seal refuse |
| `firmware_committed` | Actual commit and model publication succeeded; awaiting guest-result acknowledgment; seal refuses |
| `native` | Existing native bus command/ticket/receipt protocol; no return to firmware |
| `faulted` | No handoff or guest service; fenced close/reopen required |

Preparation, chip methods, phase queries, finish and acknowledgment run on one
serialized owner lane. Only persistence runs on one external executor. Queue
handoff and return require synchronization. No close/reopen/destruction races
are supported; the owner must fence the executor first. Lifecycle I/O and waits
must remain outside device/MMIO locks. This API does not create a thread or
wire a scheduler.

`prepare_firmware_write` creates a private, immutable `FirmwareTicket` with
actual full banks, context-bound Store payload, expected host generation and
owner epoch. It preallocates the complete replacement Micron object before any
I/O. A successful no-op returns an empty ticket; it is not a positive backing
transaction witness.

`persist_firmware` performs one real Store commit, then returns a privately
constructed `FirmwareReceipt` bound to the exact ticket. Native and firmware
ticket/receipt types are distinct; stale, duplicated, foreign-owner or reopened
epoch objects cannot acknowledge another operation. Executor code does not
read the owner-mutated phase; an early native access can latch a fault while
I/O is blocked without a data race on that field.

`finish_firmware` consumes the genuine returned receipt after synchronization.
On success it swaps the already-allocated model object; it does **not** call
`MicronFlash::complete(durable)` for synthetic erase/program operations. The
actual inactive-bank replacement is a declared firmware producer transaction.
Native per-command acknowledgments remain unchanged after handoff.

Success enters `firmware_committed`, not ready. The future OF caller must first
publish its guest result/cursor consistently, then call
`acknowledge_firmware(ticket, true)`. A failed publication calls it with false,
which faults the owner. The boolean is caller attestation, not an implemented
OF marshaller or proof of guest delivery. Failing to acknowledge cannot permit
seal. Duplicate receipts/acknowledgments refuse without repeating publication.

`seal_firmware` is one-way and does no I/O or fabricated flush. It requires an
initialized ready owner with no outstanding or unreported transaction. Early
native read/write faults the firmware owner. Pending I/O can still genuinely
commit; finish then preserves that committed result but keeps the owner faulted.
OF routing, guest-span checks and the functional all-execution-lane seal at
Trampoline-to-NK handoff are later work, not implemented here.

## Failure and process-death semantics

A prepublication Store I/O error retains old banks/model but faults firmware
handoff: ignored OF errors cannot silently lead to native startup. Conflict or
postrename uncertainty also faults the owner. The real file, rather than an
invented rollback or replacement default, determines a fenced reopen.

If durable commit succeeds but result delivery fails, the new bytes remain
committed; no claim of successful guest acknowledgment is made. If a process
dies between the two partition-header calls, only the first acknowledged call
is guaranteed present. Reopening must not complete the second header itself.
The host Store generation and guest bank generation are separate counters.

Existing all-FF, corrupt, zero/black or unknown host data never authorizes a
formatter. No host layout/version, migration, clone identity, firmware default,
ROM/media bytes, service return or consumer colour is introduced by this change.
The Store's immutable unexposed-context digest remains enforced.

## Finite controls

`test_nvram_firmware_transaction` checks the pure builder with an independent
classic validator, old-bank/complement preservation, alternating targets, A ties,
nonzero generation admission, invalid inactive/active selection, metadata and
range refusal, wrap, empty/no-op and whole-bank unchanged-prefix patches.

Host controls use the actual Store, codec and model: backing generation and
exact candidate witnesses, a blocked real executor, pending owner calls during
release/completion, native access faulting during persistence, positive native
operations after seal, cross-kind type rejection, foreign-owner receipts,
replays across reopen, committed-but-unreported refusal, prepublication failure,
postrename uncertainty and child death after rename. A second child exits after
the first acknowledged partition-header transaction; reopen preserves that
intermediate state and accepts the distinct second transaction. Existing native
adapter controls run unchanged. These are offline host acceptance, not guest
persistence or original ROM execution.

Runtime target was universal 9.2.2 / its media v02.28 / the hybrid VM policy
then shipping (guest VM declined); Coherent VM-on x native NVRAM was later
measured separately (10/10, [#3422](https://github.com/khawkins98/NewSheep/issues/3422)). Other ROM and OldWorld arms remain
separate. No runtime publication, automatic factory creation, seal wiring,
Restart/Appearance/process-relaunch or full product journey is established by
these controls; those results remain **UNMEASURED**.

The disabled [strict OF consumer](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NVRAM-STRICT-OF.md) adds copied guest-memory
contracts and explicit delivery staging. Its CPU provider and runtime admission
remain external; it does not establish the runtime acceptance listed above.
