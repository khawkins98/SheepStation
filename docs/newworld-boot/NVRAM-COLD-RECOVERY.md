# Explicit cold NVRAM recovery ownership

> **Doc status (2026-10-31): CURRENT** cold-recovery library. Its keep-current operation has no product command or UI. The separate reset owner below backs the user reset action. Overview: [native NVRAM entry doc](NVRAM.md).

Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). This host-only API preserves the admitted current Store and archives
recognized interrupted artifacts. It does not restore previous state, create banks,
format a device, publish to a guest, or bind a production command/UI. The launch
owner's [intent contract](NVRAM-LAUNCH-INTENT.md) and
[product ownership contract](NVRAM-PRODUCT-OWNERSHIP.md) remain prerequisites.

## Ownership and inspection

`ColdRecoveryOwner::open(bundle, fd)` consumes a dedicated inherited descriptor
at least64, including on refusal after adoption. It verifies the same locked open
file description for `.storage.lock`, holds the namespace directory and stable
`owner.lock` continuously, and never opens a live Store or drops ownership to
inspect corrupt current data. Close uses close-only, never explicit unlock.
The namespace must exist; only the cooperative `owner.lock` may be created.

`inspect()` returns an immutable snapshot. File type, link count, size, inode,
read result and digest are separate from envelope validity, self-declared identity,
intent correspondence, bank validity and genesis lineage. Previous is inspected
independently and never selected as fallback. Symlinks, FIFOs and unsafe hardlinks
are reported without following them. Reads are bounded to1MiB+128 per Store/orphan,
16KiB per metadata file and64MiB total; at most80 namespace entries and64 artifacts.
The canonical files are read first. Limits are conservative refusals, not cleanup.
`recovery_inspection_json()` emits schema1 facts with POSIX names, self-declared IDs,
owner epoch and ASCII digest strings hex-encoded. Error labels and integer bank
result codes remain explicit; absent decoded/selected fields mean unmeasured, not
zero. It emits no raw guest bytes and accepts no mutation authority. Production
command routing and a product reader/view remain integration work.

The factory-policy anchor is only the payload SHA256
`8f3967939fbfc336f8c687b66af458fb3f6bf2dc7039369eadc3b0e227a711f3`.
A test independently binds this to the actual version-one formatter. Recovery
never calls that formatter or constructs substitute banks. Host generation1 must
match this genesis payload; later generations are independently decoded/selected.
This is the selected virtual device policy, not a claim about physical ROM bytes.

## Plan and execution authority

`prepare_keep_current()` requires valid current envelope, matching intent/context,
valid client banks, canonical identity/journal/factory receipt, and valid generation1
lineage where applicable. Every extra active file must be a bounded singly linked
regular `.pending-*` or `.creation-committed.pending` artifact. Unknown data remains
inspectable but refuses mutation. Empty artifact sets do not mint plans.

A plan is minted under the retained owner with an OS-random nonce and owner epoch.
Its canonical wire alone is not execution authority: the same owner retains a
private one-attempt record of source facts. Execute verifies the complete source
set, byte hashes and named inodes before effects. Reopening invalidates old plans.
Current, previous and all identity/creation metadata remain byte-preserved.

The wire is unsigned little-endian, header704, entry352, SHA256-ASCII trailer64:

| Offset | Bytes | Field |
|---|---|---|
|0|8|`NSNVRC01`|
|8|4|schema1|
|12|4|total `768 + 352 * count`|
|16|4|operation1 keep-current or2 explicit resume|
|20|4|artifact count1..64|
|24|8|zero|
|32|32|nonce lowerhex|
|64|32|live owner epoch lowerhex|
|96|32|device ID lowerhex|
|128|64|context SHA256|
|192|64|current file SHA256|
|256|64|identity JSON SHA256|
|320|64|creation JSON SHA256|
|384|64|creation intent SHA256|
|448|64|genesis receipt SHA256|
|512|64|previous SHA256, zero bytes if missing|
|576|8|previous size|
|584|4|previous present0/1|
|588|4|zero|
|592|8|current size|
|600|8|current host generation|
|608|16|current dev/inode|
|624|16|namespace dev/inode|
|640|16|owner.lock dev/inode|
|656|16|transition-lock dev/inode|
|672|32|operation1 zero; operation2 raw SHA256 of original operation1 wire|

Each sorted unique entry has a safe single-component ASCII name in a256-byte
NUL-padded slot, size8@256,dev8@264,inode8@272,SHA256ASCII64@280,zero8@344.
All padding, lengths and versions are canonical; maximum frame23296bytes.
The independent stdlib [Python oracle](fixtures/make-nvram-recovery-plan.py) produces
synthetic [operation1](fixtures/nvram-recovery-plan-v1.bin) and
[operation2](fixtures/nvram-recovery-resume-v1.bin) goldens. The C++ codec is the
engine consumer; no permissive JSON-to-plan authority exists.

## Archive and durable settlement

1. Exclusively write/sync `.nvram-recovery.pending` containing the original plan;
   sync the bundle before reserving `recovery-artifacts/<nonce>/`.
2. Reserve `objects/` and `originals/`. Durably write the256-byte bundle
   `.nvram-recovery.archive-id`, binding original plan SHA and all archive directory
   inodes, then the identical `archive.identity.v1` within the archive.
3. Copy each verified source to a unique exclusive `.copy-index-random` file,
   file-sync and read back its hash. Publish `objects/index.bytes` with a
   no-overwrite hardlink, sync the directory, then remove only that verified complete
   alias. Partial attempts remain evidence; resume makes a fresh attempt.
4. Write/sync immutable `archive.plan.v1` only after all objects verify and their
   directory is synced. Canonical control files use exclusive creation. A partial
   control is not a valid publication and is never overwritten or adopted.
5. Link each original inode to `originals/index.bytes` without overwrite, sync that
   directory, reverify baseline, inventories and both original names after the
   pre-unlink fault seam, then unlink the active name and sync the namespace.
6. Reverify all baseline/archives and write/sync immutable `completion.v1`. Only
   then unlink/sync the pending marker, followed by archive-id marker and final
   bundle sync. Every failed effect/sync returns indeterminate, including the
   window after final unlink and before its sync. Marker absence is not success.

Archive identity256: magic`NSNVRAI1`,schema1@8,size256@12,nonce32@16,
originalPlanSHA64@48,archive dev/inode@112/120,objects@128/136,originals@144/152,
parent@160/168,zero16@176,SHA256ASCII64 of first192bytes@192.
Completion320: magic`NSNVRCM1`,schema1@8,size320@12,nonce32@16,
originalPlanSHA64@48,currentFileSHA64@112,archiveIdentityFileSHA64@176,
zero16@240,SHA256ASCII64 of first256bytes@256.

All archive inventories are checked, including unknown root/object/original names.
The only admitted temporary two-link states are independently proven aliases of
one planned inode: active+archived original, or complete copy+published object.
A third link, substituted inode, unknown entry or mismatched hash refuses and
preserves evidence. Ownership and named directory inodes are checked at effect
seams. This is cooperative host ownership, not protection from arbitrary privileged
writers bypassing the locks.

## Explicit resume and limits

`prepare_resume(nonce)` requires new retained ownership, the original immutable plan
from marker or archive, and the exact archive inode identity. It mints operation2
with a fresh epoch; original plan bytes and nonce remain unchanged. Protocol-produced
partial copies and original link/unlink states can resume. Complete canonical
controls may be reused after verification; partial marker, identity or canonical
control files are preserved unsupported states. Missing archive identity is not
inferred from names or timestamps. Unknown data is never pruned.

A durable completion plus all verified objects/originals permits explicit settlement
even after both markers have disappeared. The call still verifies baseline and
syncs settlement before success. `inspect_history()` distinguishes historical
completion from a current matching baseline. Later legitimate Store writes keep
historical completion valid, make the current-match fact false, and refuse an old
resume. They never authorize rollback or require deleting old evidence.

Any present recovery marker, including malformed files and dangling symlinks,
blocks LaunchOwner admission and product legacy/create/pending-creation helpers.
No automatic launch-time resume exists. A malformed history is returned as an error;
ordinary inspection still reports current/previous and marker facts without repair.

Validation uses synthetic asymmetric bytes, actual Store/formatter fixtures, real
competing processes/locks, syscall failures and actual fork exits. These establish
client/host protocol behavior, not power-loss durability or physical flash fidelity.
No guest qualification is claimed. Restore-previous, full archive/CAS/restore,
clone/import identity rebinding, production command/UI and retention policy remain
separate integration work.

## Library and policy publication barriers

A present `.library-commit.pending` in the bundle parent or
`.profile-migration.pending` in the bundle refuses cold plan creation, execution
and resume, including malformed or dangling markers. Inspection remains allowed.
Only the [corresponding publication owner](NVRAM-MANIFEST-CAS.md) may settle those
markers; keep-current recovery does not clear unrelated metadata transitions.


## Explicit stopped-Mac reset owner

`SheepStation/src-tauri/src/nvram_reset.rs` provides a separate host-only reset
owner. SiliconSheep exposes it as **Configure → Overview → Reset PRAM...**, only
while shut down and after confirmation. An explicit retry resumes its recorded
nonce; a malformed or unrelated transaction stays a refusal. It does not widen
`ColdRecoveryOwner::prepare_keep_current` to admit damaged banks.

An explicit reset keeps the Mac's profile, disks, preferences and On/Off choice,
but replaces its native-device binding. It acquires the stable bundle transition
lease and, where present, the old Store lock. Damaged ordinary records, missing
current state, conflicting identity metadata and a wholly missing namespace can
be archived without decoding their contents. Symlinks, hardlinks, pipes, oversized
records, unknown names and another pending recovery remain preserved refusals.
The inspection bound is 2 MiB per record (including the preserved library) and
seven recognized ordinary native files. Unknown engine pending histories still
belong to their existing recovery owner.

The owner records the exact old file identities, lengths and SHA-256 hashes,
profile incarnation, storage projection, bundle/lease/archive identities, and one
new device/creation transaction. It prepares canonical creation metadata and a
complete plan under `.nvram-resets/<nonce>/`. An atomic, no-overwrite hard link
publishes `.nvram-reset.pending`; both names must identify that exact complete
plan. After a checked directory sync, the old `nvram-state/` is renamed to the
archive's `native/` and the prepared metadata directory becomes `nvram-state/`.
Only the profile's native-device binding changes through the existing anchored
manifest CAS. The engine alone formats genesis and writes its receipt on next
boot. Reset never patches a bank, seeds settings or deletes disk preferences.

Launch, creation, policy, disk and full-state transitions refuse a present reset
barrier, including a dangling link or malformed file. An explicit resume uses the
recorded nonce and identities, finishes the same selection and binding, publishes
completion, then removes and syncs the barrier. It never chooses a second random
identity or rolls back later guest writes. All reset archives are retained
indefinitely; no count-based pruning or automatic restore is implemented. Before
barrier publication, an interrupted preparation can leave inert private evidence
while the active device stays unchanged.

**Nested publication limit:** interruption inside the existing manifest CAS can
leave a partial library marker, preserved-original file or completion. The reset
owner resumes only the exact recognized publication derived from its nonce. An
ambiguous nested publication retains the reset barrier and all old bytes and
requires explicit inspection; it is not automatically repaired. This is the same
preserved-refusal boundary as full-state recovery, not a claim that every possible
filesystem failure is automatically resumable. Process-crash/fault controls do
not simulate power loss or prove storage-device flush guarantees.

A reset guarantees a new native device, not a particular screen colour. Mac OS
can reapply appearance from its own Preferences file on the unchanged disk.
