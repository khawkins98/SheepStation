# Library publication and explicit policy migration

> **Doc status (2026-10-31): CURRENT** app library substrate. Overview: [native NVRAM entry doc](NVRAM.md).

Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). This metadata prerequisite provides cooperative host-side library
transactions. It does not implement full-state archive/restore, native guest
persistence, factory defaults, or production engine bindings. The sources are
`SheepStation/src-tauri/src/manifest_store.rs` and `profile_policy.rs`.

## Read and commit contract

Listing and profile lookup read the library and existing prefs without creating
files, migrating formats, normalizing prefs on disk, or rewriting the manifest.
The compatibility view retains the historical effective policy. A mutation starts
from a separate original typed projection and the exact raw JSON record; read-view
normalization is never mistaken for requested write intent.

The library accepts legacy arrays and schema 2 envelopes containing `schema`,
`revision`, `incarnations`, and `profiles`. Revision and record incarnations are
random 128-bit lowercase hexadecimal tokens. A record's incarnation survives edits
and changes after deletion/recreation. Unknown outer schemas/fields, duplicate IDs,
invalid typed profiles, unsafe file types/links, and inputs over 16 MiB refuse
writes. Unknown fields inside profiles survive unrelated mutations. Missing and
explicit null raw fields remain distinct preconditions even when serde gives them
the same typed default.

Every actual writer uses the same snapshot/delta commit path. The short exclusive
nonblocking `.library-commit.lock` follows any bundle or Store custody; nobody waits
for those owners while holding it. The stable lock is checked against its named
inode. Its non-transferable transaction guard explicitly unlocks the owned file
description before closing: close-on-exec alone lets an unrelated forked child
retain a completed transaction's lock until exec. A live guard still refuses
other owners immediately. The guard records its acquiring process ID; a forked
copy closes only its child descriptor and cannot unlock a live parent or validate
as a mutation owner. Ownership validation precedes file/inode checks. This differs from intentionally inherited bundle/Store
leases, whose ownership ends only after their close-only lifecycle. Under that lock the writer rereads the current
library, validates every typed record, and applies only requested field/ID changes.
Disjoint edits survive. Same-field changes, concurrent deletion, recreated IDs,
and a changed record before deletion refuse. No stale whole-library replacement
is permitted. These are cooperative filesystem contracts, not hostile same-user
namespace-race protection.

An actual mutation, or explicit `migrate_library_manifest_format`, publishes
schema 2. Before replacement, exact original bytes are written and synced under
`.manifest-originals/<sha256>.json`; they are never automatically pruned. Older
array-only binaries refuse the new envelope. The retained actual source-901 binary
control succeeds on the corresponding legacy array and exits 2 on an actual
schema-2 producer output, preserving bytes, names, inodes, sizes and mtimes in both
arms. This is a host profile-reader control, with no guest.

## Publication evidence and settlement

Each update retains `.manifest-transactions/<nonce>/new.json` and canonical
`plan.json`. The plan binds library, lock, journal, archive and selected old/new
inode identities, original/new byte digests, and the new revision. A synced
`.library-commit.pending` barrier precedes manifest replacement. The writer rereads
the prepared bytes and old manifest after the publication seam, then renames and
syncs the parent. Before writing completion and removing the marker it verifies
actual selected bytes/inode, original preservation, and exact journal inventory.
A durable `completion.json` binds the selected result and plan hash. Final marker
unlink and parent sync are separate checked effects.

Errors retain their type through cleanup decisions. A post-rename error is
`VisibleIndeterminate`: consumers preserve prepared disks, bundles, host exports
and prior resources. A conflict also preserves preparation because another writer
may already reference it. Definite prepublication failure permits cleanup only
when the named preparation still matches its captured inode and subtree metadata.
That witness detects replacement and in-place edits under cooperative custody; it
cannot exclude a hostile race at the final unlink. Normal bundle symlinks and
stale sockets are inventoried as leaves without following them; link targets
outside the bundle are never cleanup authority. Export cleanup additionally
requires a confirmed host-window close. User-visible errors carry retained paths.

`settle_manifest_publication(nonce)` acquires a fresh library owner and verifies
actual retained plan, archive inventory, originals, revision, hashes and named
identities. Current must be exactly the recorded old or new object. Settlement
syncs that selection and records completion; it never restores old manifest bytes
over current state. A missing marker requires exact existing completion. A
historical plan cannot authorize a later publication. Partial or unknown artifacts
refuse and remain preserved; refusal is not completed recovery.

Background OS-version, boot-time and target-validation callbacks report failed
publications through the existing Inspector warning and run-log lanes. Stopped
prefs edits, shared-folder preflight, disk attachment/removal and resize acquire
bundle custody before their first side effect. A live frameskip edit uses the
retained running lease and still checks library/policy barriers.

Rust storage acquisition checks the library barrier before and after bundle lease
acquisition. The standalone C++ launch owner refuses present library or policy
markers, including malformed files and dangling links. Cold inspection remains
available, while cold plan creation/execution/resume refuses those barriers.
These C++ APIs remain unexposed and do not establish production guest admission.

## Explicit policy migration

`migrate_profile_policies(id)` requires stopped bundle custody, rejects native or
other recovery state, and first establishes a stable schema-2 incarnation. Its
`.policy-migrations/<nonce>` archive preserves exact original library/prefs and
prepared prefs with a canonical identity-bound plan. An existing conventional
`.pre-newworld-migration` backup is never overwritten. Unknown binary/NUL or
oversized prefs refuse rather than being interpreted as migration authority.

The `.profile-migration.pending` marker is published while holding the short
library lock after the bundle lease. All manifest writers recheck policy markers
under that same lock. The owner publishes prepared prefs, CAS-patches only the
known normalization fields, verifies both actual results, and records completion
before marker cleanup. Unrelated/unknown profile fields survive. Guest NVRAM and
writable-media bytes are untouched.

`resume_profile_policy_migration(id, nonce)` reacquires custody and verifies the
actual archived source, incarnation, canonical normalizer output and exact old/new
prefs identities. It only rolls this recorded migration forward. Missing/malformed
or substituted objects refuse with originals preserved. These are internal host
APIs; no new production command or UI is enabled by this prerequisite.

## Bounded acceptance and remaining work

VERIFIED host-only controls cover actual process disjoint-field races,
same-field/deletion/recreation conflicts, raw missing/null and unknown fields,
pure reads, actual older-reader refusal, original retention, prepared/current inode
and byte substitutions, unknown archive entries, typed handover consumers, and
regular/dangling library and policy barriers.

The manifest effect matrix indexes actual open, split-write, file-sync, mkdir,
rename, completion, unlink and directory-sync effects. Each boundary runs both an
injected error and an abrupt subprocess exit, followed by fresh-process exact
settlement or byte-preserving refusal. The policy matrix separately covers 74
boundaries and 148 error/process-exit cases: 50 resume and 98 remain unsupported
and preserved. Partial plans/markers/completions are deliberately not guessed.
These are process-crash/filesystem-error controls, not power-loss durability proof.

Full-state copying, all-writable-media archive verification, restore epochs,
clone/import provenance, and engine-owned restore authority remain separate work.
The existing disk-only restore refusal for native state remains. This metadata
settlement is not media rollback, guest flush proof, or R6/R7 acceptance in the
[end-to-end design](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md). No guest arm was run here: ROM,
VM policy, and boot medium are N/A for these synthetic host fixtures.
