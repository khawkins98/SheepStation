# Durable Core99 parameter-bank adapter

> **Doc status (2026-10-31): CURRENT.** This page owns the layout-2 payload and the DurableFlash owner used by the accepted wire. The "no guest publication" statement below predates the wire. Overview: [native NVRAM entry doc](NVRAM.md).

**Library implementation, Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681); no guest publication or persistence
acceptance.** `DurableFlash` connects the [selected Micron model](NVRAM-MICRON-FLASH.md)
to [store v1](NVRAM-STORE-V1.md). CPU routing, OF/native publication, firmware
creation authority, VM metadata, migration and product acceptance remain separate
requirements in the [NVRAM design](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md).

The optional [pre-native firmware transaction API](NVRAM-FIRMWARE-TRANSACTIONS.md)
adds a separately typed virtual firmware producer phase on this same owner.
It preserves this page's native-only command contract and does not initialize
factory state or connect OF/CPU routing. Firmware commits must not be counted
as native byte-program acknowledgments.

## Admitted bytes and format

Only chip-relative `[0x4000,0x8000)` is exposed: two 8192-byte parameter blocks
from the selected bottom-boot x8 device's Figure 3 geometry. The adapter is not a
complete boot-flash persistence implementation. It accepts a supplied 1 MiB model
context but rejects guest accesses outside those two blocks. No ROM/default image
is generated or embedded. Unexposed bytes remain immutable model context.

Store format version stays 1; its layout field explicitly admits identifier 2
(`core99_parameter_banks`). Layout 2 payload is exactly **16448 bytes**:

| Payload offset | Length | Meaning |
|---|---|---|
| 0 | 64 | Lowercase ASCII SHA-256 of the supplied full context after zeroing only `[0x4000,0x8000)` |
| 64 | 16384 | Exact parameter-bank bytes in increasing chip-offset order |

The ordinary store envelope additionally binds version, layout, immutable VM
identity, host generation, exact length and checksum. The adapter compares the
context digest before constructing the chip. A changed unexposed context refuses
without changing the store; supplied bank-window bytes are ignored when loading
an existing store. This is corruption/compatibility binding, not authentication.
The context hash is not the VM identity or guest flash generation.

`encode`/`decode` and `Store::open_owned` retain their layout-1 synthetic defaults.
New `encode_for_layout`, `decode_for_layout` and `open_owned_layout` require an
explicit layout. No synthetic, raw XPRAM, full-chip or CUDA image is implicitly
converted. The codec validates layout-2 length; the adapter checks its context
binding. Guest-invalid headers and intentional zero/black bytes remain untouched.

## Initialization and recovery authority

`open_owned` performs synchronous lifecycle I/O and holds the stable exclusive
store lock. A missing current and previous file returns `missing` with the store
owned but no chip constructed. This means **uninitialized owned storage**, not
proof that a VM has never existed: the store deliberately preserves orphan
transaction files. Future factory creation needs separate explicit provenance.

`initialize` also performs synchronous lifecycle I/O. It requires exact caller-
supplied parameter bytes and an uninitialized owned store, durably publishes them,
then attaches the chip. It does not format partitions, create signatures or select
colours. Existing state cannot be overwritten by calling initialize again.
Invalid/truncated/wrong-layout/wrong-identity/context-mismatched state is refused,
never reclassified as new. An initial pre-publication failure allows an explicit
retry; uncertainty after rename keeps the chip unavailable until fenced reopen.
No initializer is called automatically from a load error, read, write or teardown.

## Two lanes and actual acknowledgment

The owner serializes chip methods on one lane. One separate safe executor performs
filesystem work; queue submission and result delivery must synchronize the lanes.
There is no hidden worker or thread-safe global API. All lifecycle operations
(open/initialize/close/destruction) require executor fencing and run outside
MMIO/fault locks. The eventual engine owner must enforce this contract.

1. A byte command makes a real model operation pending/busy. `prepare` validates
   the full operation footprint, obtains the model's one-time execution claim,
   verifies the unchanged complement outside the window, and captures immutable
   raw banks plus expected host generation in a private ticket. It does no I/O.
2. `persist` on the executor accepts that exact live ticket once, binds the
   context, and calls the real store transaction. Its private receipt contains
   the actual result; callers cannot construct an authoritative successful one.
3. Only after result delivery does owner-lane `finish` complete that model token.
   Success means the actual store commit returned success. Known pre-publication
   I/O failure reports a chip operation error and retains the completed image.
   Conflict or indeterminate publication quarantines the chip until fenced reopen.
   Stale, duplicate or foreign tickets/receipts cannot complete a new operation.

Chip reads and command writes may continue while the executor is busy; they do
not touch the store snapshot. In particular initialize rejects an existing chip
before reading Store state, so it cannot race executor publication. FF does not
cancel busy work. Suspend follows the model's prepared-operation race policy.
No fsync, file copy or wait is performed under a model/MMIO callback lock.

An acknowledged host transaction is distinct from guest cache flush. This adapter
has no native service, guest memory or atexit save, and cannot prove Appearance,
Restart, process lifecycle or factory initialization acceptance. File sync/rename
establishes the store's process-crash contract, not storage-hardware power-loss
fidelity. Per-byte snapshot/backup cost and latency remain integration costs to
measure; no batching silently weakens acknowledged operation durability.

## Validation boundary

`test_nvram_durable_flash` exercises the actual codec, POSIX store, model and
adapter with asymmetric supplied bytes. It covers layout isolation, exact length,
context mismatch, explicit initialization, ownership, busy-before-acknowledgment,
full-bank complement, program/erase and fresh reopen, private receipt replay,
pre-publication failure and post-rename quarantine. A real executor is blocked
inside write while the owner attempts initialization/read/FF; concurrent owner
calls continue until publication completes. Child death after current rename but
before model acknowledgment is followed by a fresh reopen of the actual file.
Creation failures are separately tested from update failures.

External ThreadSanitizer and semantic mutation receipts are retained outside Git
under `/Users/Shared/macemu/dumps/nvram-durable-bridge-20261028/`. Removing the
initialization guard before snapshot produces an actual TSan race report; the
fixed baseline passes. False acknowledgment without commit, ignored context,
missing quarantine and synthetic-layout alias variants must be rejected. The
focused check count varies with executor scheduling and is not a reliability rate.
Final branch-tip gate results belong in the PR; focused controls are not product
or whole-gate acceptance. Linux runtime/power-loss and all guest outcomes remain
UNMEASURED unless their own receipts say otherwise.

## Launch snapshot verification under continuous ownership

`DurableFlash::verify_launch_snapshot` is serialized lifecycle I/O for an idle
firmware owner, before OF entry. It calls `Store::verify_current` without closing
the store, replacing its lock inode, or reconstructing the chip. The store
revalidates the named owner-lock inode, re-reads and decodes the actual current
envelope, and requires its generation and payload to equal the authoritative
committed snapshot. The bridge additionally checks its context binding. Success
returns a new immutable snapshot of those decoded bytes, not the cached pointer.

Native, pending, unreported and faulted phases refuse before accessing executor
state. Refusals preserve the caller's output. A failed actual verification
quarantines the session and retains its locks and original files; it does not
clear uncertain state or permit firmware-to-native seal. Explicit stopped-owner
reopen is separate from this verification API.

Generation zero returns missing without attesting creation authority. An
already loaded file disappearing also produces a failed verification and a
faulted owner: **that result must never authorize formatting**. Missing current
state, abandoned `.pending-*` files and existing-device provenance are distinct
facts. The general Store preserves pending remnants; the launch owner must
independently refuse ambiguous creation artifacts under ownership. This API does
not enumerate a product namespace, establish factory-new intent, publish a
creation receipt, validate app metadata or make a VM Ready.

Host controls cover actual modified payload/generation/identity, corruption,
missing and hardlinked current files, replacement of the named lock inode,
read failure, output preservation, retained exclusion and explicit reopen.
Firmware controls also call verification while the real persistence executor
is blocked and before delivery acknowledgment. Guest lifecycle, Restart,
Appearance persistence and product admission remain unmeasured.

## Separate bank-checkpoint policy

Ken's 2026-10-30 decision admits the explicit, one-way checkpoint policy used by
[BankCheckpoint](NVRAM-BANK-CHECKPOINT.md). It serializes the same borrowed chip
owner, excludes firmware and per-byte transaction APIs, and completes operations
as `volatile_memory`, never `durable`. Its safe worker persists complete parameter
banks using the existing context-bound Store. Only actual Store success advances
the checkpoint generation; failure stops further Store attempts while genuine chip
access continues in volatile mode, and clean exit/Restart refuses. Crashes may lose
volatile acknowledgments since the latest checkpoint. This does not weaken the
per-operation contract of `prepare`/`persist`/`finish` above or manufacture its
private receipts. No production caller chooses this policy here.
