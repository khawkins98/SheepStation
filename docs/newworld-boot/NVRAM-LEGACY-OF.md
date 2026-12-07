# Bounded legacy OF nvram component

> **Doc status (2026-10-31): CURRENT.** This is S1 of [#2681](https://github.com/khawkins98/NewSheep/issues/2681), used by the accepted wire. Live acceptance of the composed route is recorded in [NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md#retained-s3-s5-acceptance-2026-10-31). Where the text below calls Appearance and Restart later acceptance, it predates that record. Overview: [native NVRAM entry doc](NVRAM.md).

S1 of [#2681](https://github.com/khawkins98/NewSheep/issues/2681) supplies an explicit, default-off component for the existing
Trampoline OF path. It does not publish a native driver/carrier, register MMIO,
activate the native engine or cold provider, or run a guest. The later
[default-off composition](NVRAM-NATIVE-WIRE.md) supplies an explicit runtime
caller; the normal constructor remains unchanged.

`of_ci_create_core99_nvram_legacy` keeps the existing mac-io nvram tree and borrows
an `of_nvram_backend`. `OfNvramBridge` can supply that backend from the existing
DurableFlash owner and executor. Only the exact opened nvram instance can use
size/seek/read/write through this boundary; unrelated calls keep the legacy
dispatcher. The attachment-strict and whole-strict selectors remain separate.
Raw callback calls cannot bypass the bounds boundary for those nvram operations.

## Memory and transaction contract

`TrampOfciFlatRam` is an explicitly supplied pre-NK allocation contract: one
contiguous RW allocation represents the specified guest interval at identical
byte offsets. The caller keeps it mapped and serialized through persistence and
output delivery, with no nested execution, remapping or concurrent mutation.
This is not an architectural provider, proof from a numeric pointer, or a later
VM-on memory contract. The API refuses absent/overflowing geometry. A future
runtime caller must establish this flat contract before opting in; S1 tests use
synthetic owned RAM and do not establish that production binding.

After identifying the exact nvram instance, the checker requires the complete CI
frame, bounded service/method string,
payload and result cells before staging. It rejects output/input and output/output
overlap, count overflow, nonempty null/sentinel/outside-RAM spans and requests
larger than one 8192-byte bank. It copies input into temporary host staging;
there is no second authoritative NVRAM image. Only actual output prefixes and
return cells are copied back; the requested read tail is preserved at EOF.
Unknown nvram methods are refused without delegation. The return value 1 means
legacy fallback with no checker effects, including unclassifiable header/frame/
count/service failures before the target is known. Raw dispatch still refuses
nvram storage calls, so this fallback cannot bypass the bounded nvram path. It
does not add bounds guarantees to the pre-existing legacy dispatcher. Return 0
means handled, -1 means pre-effect
refusal, and -2 means an unreported failure after possible durability/publication
in the unbound component. The runtime binding converts -2 into OF failure and a
process-sticky nvram quarantine, emits `[OFCI-LEGACY-NVRAM]`, and refuses further
effects on that nvram instance. Unrelated/unclassified calls still fall through
to legacy dispatch; persistence failure cannot disable the rest of OF. Unbind/rebind cannot clear the latch. The exit/Restart consumer suppresses
clean exit 75 and reports 70. No uncertain write is retried or reported successful.
Other strict/attachment bindings retain their separate failure policies.

Each instance has an independent cursor. Size is exactly 8192; seek accepts
high cell zero and offsets through 8192. Read clamps at EOF and returns actual
count; write past EOF returns a failure cell without partial publication. Missing,
invalid, uncertain or sealed backing refuses, including size/seek: a constant
logical size alone is not a backing witness. No refusal seeds a factory image.

The existing transaction engine stages cursor/results, invokes backend
prepare/persist/finish, and acknowledges actual delivery before cursor publication.
The DurableFlash firmware transaction updates the inactive bank and outer
metadata, so Trampoline header writes do not leave an invalid bank Adler.
No-op and failed delivery still require the context seal check. Handoff requires
both `of_ci_nvram_can_seal` and `DurableFlash::seal_firmware`; S1 adds no lifecycle
framework or native handoff. A persisted but undelivered write may exist after
reopen; it is quarantined/unreported, never claimed rolled back or retried as
successful. Unrelated raw legacy calls retain their existing behavior and limits.

## Offline evidence and remaining work

`test_ofci_nvram_legacy` links the actual bridge, DurableFlash and Store. It uses
synthetic flat RAM and the existing explicit virtual formatter only for new test
fixtures. It checks whole-bank/metadata readback, cursor/EOF/range errors,
Trampoline-style find-existing versus two-header creation in free space, exact
unaffected bytes, checksum coherence, actual close/reopen, missing/invalid/sealed
state, persistence and delivery faults, bounds/alias refusals and unrelated
handle/tree regression. This executes no ROM, CPU provider, boot or guest.

The [checkpoint component](NVRAM-BANK-CHECKPOINT.md) supplies bank-page protection
and scalar MMIO routing; software registration alone would not revoke WAVE1
backing. The default-off composition still needs authentic
native service/call lifetime safety. Appearance, intentional black, Restart,
process relaunch and product recovery remain later acceptance. The source-only
partition derivation is recorded in the maintainer-local scope-review probe;
[firmware format](NVRAM-FIRMWARE-FORMAT.md) owns partition/metadata policy.
