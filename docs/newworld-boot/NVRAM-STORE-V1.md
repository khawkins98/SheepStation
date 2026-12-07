# Isolated NVRAM store v1

> **Doc status (2026-10-31): CURRENT.** This page owns the Store envelope and file transaction used by the accepted wire. "No guest integration" below describes this module on its own. Overview: [native NVRAM entry doc](NVRAM.md).

**Implemented P1 substrate; no guest integration. Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681).**
The [end-to-end design](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md) still owns the unimplemented
device, firmware and native-service contracts. Layout 1 remains synthetic opaque data. The explicit
[durable bank adapter](NVRAM-DURABLE-FLASH.md) additionally admits context-bound
parameter layout 2 without guest publication. It changes no launcher, XPRAM, ROM or guest defaults.

## Envelope

All integers are unsigned big-endian. The fixed header is 128 bytes; no extensions
are admitted in v1. Layout-1 payload is opaque, from zero through 1 MiB; layout 2 is exactly
16448 bytes as specified by the adapter. Length is exact,
including no trailing bytes. SHA-256 uses the existing portable
`rom_identity_digest.hpp` implementation; it detects corruption, not malicious
replacement by someone with write access.

| Offset | Size | Value |
|---|---|---|
| 0 | 8 | ASCII `NSNVRAM1` |
| 8 | 4 | Version 1 |
| 12 | 4 | Header length 128 |
| 16 | 4 | Explicit layout identifier: synthetic 1 or context-bound parameter banks 2 |
| 20 | 4 | Payload byte count |
| 24 | 8 | Nonzero host generation |
| 32 | 32 | Identity: 1-32 printable non-space ASCII bytes, zero-padded |
| 64 | 64 | Lowercase ASCII SHA-256 of the entire envelope with these 64 bytes zeroed |
| 128 | variable | Opaque payload |

No native struct layout is serialized. The codec rejects unknown versions/layouts,
identity mismatch, invalid lengths and digest failure without changing its output.
Generation zero exists only in memory for a newly opened missing store.

## API and ownership

`ns_nvram::Store::open_owned(directory, identity)` opens an existing directory;
its owner creates the private directory. `owner.lock` is a stable inode with a
nonblocking exclusive flock held until close/destruction. Relative aliases and
symlink aliases of the directory resolve to the same lock. Data and lock files
must be regular, singly linked, and not symlinks. The lock is never removed.
All users must cooperate with this protocol; a hostile external actor replacing
the directory/lock is outside its guarantee. Caller serializes methods; this is
not a thread-safe guest device API. The API is not usable from signal/MMIO paths.

`snapshot()` returns an immutable independently retained snapshot. `commit(g,p)`
checks expected generation, validates the replacement and rereads the current
published bytes before retaining them as `previous.v1`. It then publishes the
next `state.v1`. Each publication uses an exclusive same-directory temporary,
complete write loop, file fsync, rename and directory fsync. EINTR/short read and
write are handled; generation overflow refuses. No process teardown save exists.

A successful commit establishes an ordered, process-crash durable file transaction
under the filesystem's fsync/rename contract. It is not a device acknowledgment or
a power-loss guarantee; Darwin full-sync and hardware persistence are unmeasured.
Linux is a portability target, not a locally exercised runtime claim.

Before a rename failure, current state stays unchanged; retaining previous may
already have completed. After rename, directory-sync failure returns
`indeterminate`, invalidates snapshot access and refuses further commits until
close/reopen. It does not claim rollback or successful durability. This applies
to both previous and current publication: a caller must inspect the reopened
validated state. A process crash can similarly expose either completed generation.

Open never promotes temporary files or `previous.v1`. Missing current alongside
previous refuses rather than silently resetting; malformed current refuses even
when previous is valid. Corrupt input stays untouched. Orphan temporaries remain
for diagnosis, with bounded creation attempts; operator cleanup is deliberately
outside this API. Missing current without previous represents an empty new store,
even with orphan temporaries from an interrupted first creation. No bytes from
those temporaries are used. This generation-zero outcome is permitted only when
no successful first commit has been acknowledged; it is not recovery of an
existing committed store. Recovery selection is a future explicit transaction.

## Tests and limits

`test_nvram_image` tests asymmetric payloads, every byte corrupted individually,
every truncation boundary, extra bytes, bounds, identity/version/layout refusal.
`test_nvram_store_unix` covers competing processes and path aliases, hardlinks,
immutable snapshots, generation conflict/overflow, byte-exact previous retention,
short I/O, read EOF/write-zero refusal, read/write/file-sync/directory-sync EINTR,
write/sync/rename failures, post-rename indeterminate state, and actual child
termination at first-creation and replacement boundaries followed by reopen. A local fault callback
is injected explicitly by tests; no environment control or guest hook is added.
Tests leave uniquely named `/tmp/ns-nvram-test-*` directories as failure evidence.

No test establishes native initialization, cache flush, user-colour persistence,
Restart, or product support. Required implementation gates and platform results
belong in the implementation PR's exact-tip evidence.

### Explicit verified lifecycle re-read

`Store::verify_current` re-reads the actual `state.v1` under the continuously held
`owner.lock`, validates that the named lock still identifies its singly linked
regular inode, decodes the admitted identity/layout, and compares the actual
payload and generation to the committed in-memory snapshot. On success it
returns a new immutable decoded snapshot. It performs no publication or repair.
On failed verification it preserves output/files, quarantines the open session,
and retains exclusion. Serialized callers must fence all executor work first.
An uninitialized generation-zero owner returns missing; this is not a clean-new
namespace attestation. Product creation must separately inspect pending remnants
and establish explicit new-device intent.
