# Product NVRAM ownership substrate

> **Doc status (2026-10-31): CURRENT.** This page owns app-side identity, creation records and `TransitionLease`. Since [#2759](https://github.com/khawkins98/NewSheep/issues/2759), SiliconSheep creates and launches native devices through this substrate (Remember PRAM settings). The statements below saying that no production creation or inherited-FD launch is enabled, or that a present namespace blocks launch, predate it. The current app contract is in [NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md#siliconsheep-remember-pram-settings). Overview: [native NVRAM entry doc](NVRAM.md).

Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). This is an unexposed product contract, not guest persistence or
hardware acceptance. The Rust implementation is
`SheepStation/core/src/nvram_ownership.rs`. Since 9.4 an eligible existing profile without a
recorded Off acquires its NVRAM identity at its next cold start
([contract](NVRAM-NATIVE-WIRE.md#siliconsheep-remember-pram-settings)); loading or listing a
profile still creates nothing. Profile names, Unicode folder IDs and paths are
not device identity. No production creation or inherited-FD launch is enabled.

## Identity and creation

The bundle namespace is `nvram-state/`. The app owns `identity.json` and
`creation.json` and canonical `creation.intent.v1`; the engine owns `state.v1`, `previous.v1`, `owner.lock` and
`creation-committed.json`. Any present namespace, including a dangling symlink,
blocks launch, duplication and disk-only restore until the engine integration
is qualified. Rename only updates the existing profile name.

`identity.json` is a strict object with these fields:

| Field | Contract |
|---|---|
| `schema` | 1 |
| `id` | Immutable OS-random 128 bits, 32 lowercase ASCII hex characters |
| `machine_contract` | `core99-mt28f008b3-bottom-x8-v1` (selected virtual machine, not historical BOM) |
| `format_version` | 1, the NewSheep firmware formatter version |
| `envelope_version` | 1, the host Store envelope version |
| `store_layout` | 2, context-bound bank payload layout |
| `context_sha256` | Exact 64 lowercase hex characters supplied by the engine contract |

The context digest is not a path hash. The bridge contract hashes the full
supplied 1 MiB context with `[0x4000,0x8000)` zeroed. Bank-update policy version
is a separate domain; none of these fields is a ROM bank generation.

`creation.json` has exactly `schema: 1`, `provenance: "explicit-new-vm-v1"`,
`identity` (the complete object above), and `transaction` (a separately generated
32 lowercase hex ID). `begin_new_device` requires a live bundle transition lease
and reserves a previously absent namespace with exclusive directory creation.
It syncs the directory entry, creates/syncs the journal, creates/syncs the
canonical intent, then creates/syncs the identity. It never creates a Store. Randomness alone does not establish creation
authority; this API is reserved for a future explicit managed-new-VM transaction.
Loading a profile, finding missing metadata or running the formatter cannot call
it implicitly.

**Unused creations are moved aside, never deleted** (`set_aside_unused_creation`). If the save that
binds a new device fails, or the app stops between the two, a namespace is left that no Mac is bound
to. It is renamed to `<bundle>/.nvram-unused.<32 hex>` only when the profile has no device and the
folder holds nothing but regular files named `creation.json`, `creation.intent.v1` and
`identity.json`. An engine that opens a store creates `owner.lock` before anything else
(`nvram_store_unix.cpp`), so a store that was ever opened does not match and refuses as before.

Failures preserve artifacts. There is no automatic deletion, reformat or rollback
to an apparently new device. `resume_pending` requires the exact known journal
and only accepts the three app-owned filenames. A journal-only interruption can
publish its original canonical intent and identity; an empty namespace, corrupt JSON, unknown schema,
mismatched journal/identity, receipt, Store, lock or unknown file refuses recovery.
All JSON objects reject unknown fields; records are bounded and must be regular,
singly linked files. This is cooperative ownership, not protection from a hostile
process replacing directory ancestors while an operation runs.

## Engine boundary

The exact selected context, intent offsets and canonical JSON byte rules are
specified in [NVRAM-LAUNCH-INTENT.md](NVRAM-LAUNCH-INTENT.md). Only that explicit
virtual context policy is admitted by the successor creation API.

The agreed scalar handoff names are `--nvram-id`, `--nvram-context-sha256`,
`--nvram-store-dir`, `--nvram-transition-fd`, and `--nvram-create-transaction`.
The final flag is only valid for an explicit pending transaction. These are
explicit transport names in Python/slot wrappers and the standalone owner;
production engine/app callsites remain disabled. The engine
must validate identity, context, Store layout and inherited descriptor before
publication; it does not need a JSON parser for app metadata.

The engine receipt is a strict JSON object with `schema: 1`, `id`, `transaction`,
`machine_contract`, `format_version`, `context_sha256`, `store_generation`, and
`store_payload_sha256` (64 lowercase hex). `CreationReceipt::matches_pending`
checks correspondence only. It cannot attest that the Store exists or reopened
successfully and never promotes a profile to Ready. Real durable Store validation
and engine receipt publication remain integration work. The app never writes
`creation-committed.json` and never treats formatter success as a commit receipt.

## Transition lease

All existing stopped storage operations and running VM guards use the stable
bundle `.storage.lock` through `TransitionLease`. The lease checks a regular,
singly linked inode, uses exclusive nonblocking `flock`, never unlinks the file
and never breaks it by age. Clones share an open-file description so a reservation
can survive removal of a running entry. Release is close-only: explicit
`LOCK_UN` would unlock every inherited holder. The engine's Store `owner.lock`
is independent.

`inherit_for_command` prepares a dedicated duplicate and clears `FD_CLOEXEC` only
inside the child `pre_exec` hook. Direct-exec tests prove exclusion while the child
lives after parent guards close, including abrupt parent process exit. The successor fake-engine suite additionally exercises actual `pass_fds` through
Python/slot/env, sequential real `cmd_boot` restart, abrupt Python exit and signal
cleanup. Log-follower/watchdog subshells close the dedicated FD before work. These
are host fixture results, not production engine/guest adoption.

Rust restart now clones the same Arc outside the running entry before removing it
and passes that reservation into relaunch, retaining it through an explicit failed
pre-spawn outcome. Failed child inspection retains the entry and lease instead of
publishing Stopped. Real host-child exit-75/ECHILD tests cover these paths. Engine
provider/seal/teardown and full product admission remain prerequisites to enablement.

Sources for the descriptor contract: Apple's
[flock(2) notes](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/flock.2.html)
and Rust's [CommandExt safety contract](https://doc.rust-lang.org/std/os/unix/process/trait.CommandExt.html).

## Remaining transitions

Clone/import-as-copy needs a new identity and an engine-rebound envelope; copying
old identity and Store bytes is forbidden. Full-state backup/restore must include
the bound Store and disk transaction; disk-only restore currently refuses an
NVRAM-owned bundle. The feature remains unexposed until these transitions and
real engine creation/reopen, wrapper handoff and restart ownership are qualified.
There is no guest boot, native service coherence or persistence acceptance from
these product metadata and host lock tests.

Library metadata publication, pure compatibility views, and explicit policy/prefs
migration are specified in [NVRAM-MANIFEST-CAS.md](NVRAM-MANIFEST-CAS.md). Their
settlement does not authorize native full-state restore or production enablement.
