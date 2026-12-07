# NanoKernel/DR seam manifests

This directory is the offline, versioned adapter catalogue for SheepStation's typed
NanoKernel/ROM-DR integration boundary. It answers one narrow question:

> Under an exact admitted ROM identity, which exact instruction tuple names
> which semantic DR event?

It does **not** answer which guest address realm owns an operand. A manifest
match returns only a semantic event ID. Effective, machine-pointer, DR-private,
or unresolved ownership must later come from an independently authenticated
runtime context and translation witness.

## Files

- `v1/v02.27.json` pins the existing v02.27 runtime admission identity, exact
  PPC/M68K adapter tuples, and eight conditionally admitted semantic families.
  The eighth is only the exact StartInit BSR push, bounded relocation, and RTS
  lifecycle; generic call and return populations remain explicitly rejected.
- `v1/v02.27-oracle.json` checks portable ordering and producer/consumer
  relationships using symbolic objects and transaction IDs.
- `../nk_dr_seam_manifest.py` strictly validates and replays both files.
- `../test_nk_dr_seam_manifest.py` exercises the positive contract and its
  fail-closed cases.

Run the focused gate from `SheepShaver/`:

    make test-nk-dr-seam-manifest

## Lookup and authority

An adapter key is the complete tuple:

    (exact runtime admission identity, execution world, exact PC, exact opcode bytes)

PC-only matching, ranges, masks, wildcards, opcode families, and shortened
hashes are invalid. The same PPC adapter can participate in different semantic
families—ordinary JSR, nested handler call, and MixedMode all use e10/e24/e28—
so its event ID is not sufficient transaction authority either. The later
boundary must supply and revalidate the producer, owner, stack/context frame,
and mapping witness.

The schema deliberately rejects fields named `realm`, `route`, `domain`,
`backing`, `physical`, `effective`, or `host_pointer`. This is not cosmetic:
putting a realm beside a known PC would recreate the [#1006](https://github.com/khawkins98/NewSheep/issues/1006) failure mode where a
version clue silently became backing authority.

## Evidence classes and limits

- `static-hashed` authenticates only the listed bytes in the retained decoded
  ROM artifact.
- `newsheep-captured` authenticates a producer/consumer relationship observed
  in SheepStation, but is not independent hardware confirmation.
- `qemu-portable` authenticates portable guest semantics such as translated
  MixedMode target reads and return push. QEMU run-local addresses do not
  transfer to SheepStation.
- `architecture-rfc` owns the integration contract, not a runtime observation.

The decoded `rom901.bin` evidence hash is intentionally separate from runtime
ROM admission. Runtime identity continues to come from
`src/include/trampoline_loader.h`; the manifest test cross-checks that row so
the two cannot drift unnoticed.

Oracle fixtures may contain symbolic object references, word offsets, exact
instruction values, ordering, and translation-shape assertions. They may not
compare run-local EA, PA, GPA, stack, heap, PageArray, or host-pointer values.
A passing replay proves catalogue consistency, not routing correctness or boot
progress.

The StartInit BSR fixture is deliberately SheepStation-only. Its two 68k
instructions are pinned to the raw admitted decoded-ROM hash, while its DR
push/relocation/RTS relationship comes from bounded live observations across
both engines. The retained QEMU evidence has no exact joined instance of that
relocated lifecycle, so the fixture claims no portable QEMU confirmation and
no numeric stack-cell or address-realm authority.

The ordinary-JSR fixture likewise admits one bounded population only:
`0x50066592` through the exact `0x68067e0c..0x68067e2c` producer/push
compound, its matching RTS compound, and resumed `0x50066594` continuation.
Its balanced-return relation is SheepStation evidence, not an extension of the
MixedMode QEMU fixture. Other dynamic calls and the shared return-dispatch
target remain rejected unless they acquire their own producer-backed join.

The exception fixture admits the exact `0x6806d7d0: stw r24,2(r1)` saved-PC
producer only inside the fully banked entry sequence and through its admitted
`0x6806d7d4` successor, handler-target load, frame-vector store, first fetch,
and exact `0x6806d7e4` commit successor. The relation identifies the frame and
handler being populated; it does not join the saved PC to the retained RTE
observations, authorize a pop, or admit an unbanked entry. QEMU supplies no
independent exact instance here.

## Adding or graduating a seam

1. Pin exact source bytes under a fully admitted ROM identity.
2. Record a live producer/consumer join. A hot PC or downstream sink is not
   enough.
3. State what QEMU or another oracle does and does not observe.
4. Add the exact adapter tuple and a semantic event, without a realm field.
5. Add a non-vacuous relationship that exercises the event.
6. Add bit-flip, wrong-world, ordering, ownership, and unmatched negatives.
7. Remove an explicit reject only for the authenticated population; generic
   unmatched occurrences remain rejected.

If any exact value or owner is unresolved, keep the family in
`explicit_rejects`. Never fill a gap from recollection, infer a backing from a
walk miss or PTE hit, or copy a QEMU numeric address into the SheepStation
contract.
