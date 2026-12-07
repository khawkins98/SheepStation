# Canonical NVRAM launch intent v1

> **Doc status (2026-10-31): CURRENT.** This page owns the intent record and the `--nvram-*` contract. The engine side is live behind `NS_NVRAM_NATIVE_WIRE=1` (see [NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md)). The product callsite is SiliconSheep's Remember PRAM settings ([#2759](https://github.com/khawkins98/NewSheep/issues/2759)); shared creation for supervised CLI callers is [#2763](https://github.com/khawkins98/NewSheep/issues/2763). Overview: [native NVRAM entry doc](NVRAM.md).

Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). Unexposed integration contract, no default or Ready activation.
The authoritative app-owned `nvram-state/creation.intent.v1` is exactly 288 bytes.
Integers are unsigned little endian. All reserved bytes and string padding MUST
be zero; decoder reconstructs and compares every byte. No extension fields exist.

| Offset | Bytes | Meaning |
|---|---|---|
| 0 | 8 | ASCII `NSNVI001` |
| 8 | 4 | Intent schema 1 |
| 12 | 4 | Total length 288 |
| 16 | 4 | NewSheep firmware format 1 |
| 20 | 4 | Store envelope 1 |
| 24 | 4 | Store layout 2 |
| 28 | 4 | Context policy numeric ID 1 |
| 32 | 32 | Immutable device ID, lowercase ASCII hex |
| 64 | 32 | Creation transaction, lowercase ASCII hex |
| 96 | 64 | Context SHA256, lowercase ASCII hex |
| 160 | 48 | NUL-padded `core99-mt28f008b3-bottom-x8-v1` |
| 208 | 64 | NUL-padded `newsheep-core99-parameter-only-erased-context-v1` |
| 272 | 16 | Reserved zero bytes |

Context policy 1 constructs a 1 MiB virtual image filled with 0xff, then zeroes
`[0x4000,0x8000)` only for digest calculation. Both languages compute independently:
`6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571`.
Only parameter banks may be exposed by the selected native provider; the erased
complement is explicit virtual policy, not historical ROM/board topology evidence.

Golden synthetic records live in `fixtures/nvram-creation-intent-v1.bin`,
`fixtures/nvram-identity-v1.json` and `fixtures/nvram-creation-v1.json`. The binary
was independently constructed with Python struct/SHA256, not the C++ or Rust codec.
Device ID is `0123456789abcdef0123456789abcdef`; transaction is
`fedcba9876543210fedcba9876543210`. Both production codecs must match exactly.

JSON views retain the schemas in [NVRAM-PRODUCT-OWNERSHIP.md](NVRAM-PRODUCT-OWNERSHIP.md).
For this launch protocol they use compact serde field declaration order, no spaces,
no trailing newline; the golden JSON files define exact ordering. Engine reconstructs
canonical JSON from its independently validated intent and compares actual file
bytes, rejecting even semantically equivalent noncanonical input. App also uses
strict serde and compares the decoded fields. This avoids a second JSON parser
without treating CLI strings as creation authority. Earlier unexposed pretty JSON
is not silently migrated or treated as a new device.

Creation order is durable journal, durable canonical intent, durable identity view;
exclusive namespace reservation and same-transaction pre-engine resume only.
A partial or unknown record, mismatch, engine artifact, orphan `.pending-*` file
or any unknown namespace entry refuses unchanged. Store `missing` does not attest
clean-new state; launch owner performs its own census under retained Store lock.

`--nvram-id`, `--nvram-context-sha256`, `--nvram-store-dir` and
`--nvram-transition-fd` must match this record and a dedicated inherited locked
bundle `.storage.lock` descriptor. `--nvram-create-transaction` is allowed only for
a matching explicit pending transaction. Engine consumes the dedicated FD>=64 on
call, including refusal, never unlocks shared description, and uses separate Store
`owner.lock`. The codec contract itself enables no runtime callsite. The one product
callsite is SiliconSheep's "Remember PRAM settings"; see
[SiliconSheep: Remember PRAM settings](NVRAM-NATIVE-WIRE.md#siliconsheep-remember-pram-settings).

`creation-committed.json` attests actual durable genesis generation 1 and payload
SHA256, confirmed by bridge verified reread under continuous Store ownership.
An actual current generation 1 must equal its attested genesis payload even when
the receipt already exists; different current payloads require later generations.
It uses the approved receipt fields in canonical compact order followed by one
newline. Later current Store generations are separately validated; the genesis
hash is not a current-state hash. A missing receipt may be recovered only from
verified exact generation-1 genesis and its original intent. A valid receipt with
missing/invalid Store never authorizes formatting. Publication ambiguity refuses.

Receipt publication uses exclusive `.creation-committed.pending`, complete write
and file sync, atomic no-overwrite link to final, directory sync while pending
still exists, then pending unlink and cleanup directory sync. Before link sync is
known durable, every failure preserves pending evidence; census refuses it before
normal single-link checks. Unlink/cleanup sync failures are indeterminate for that
attempt. Later admission requires no pending, a canonical singly linked receipt
and verified current Store; no automatic cleanup, overwrite or adoption occurs.

The owner snapshot accessor returns immutable **admission** state, not live status
after subsequent OF/native writes. Pure formatter use on loaded valid state only
computes independent expected genesis for receipt comparison; it grants no new
authority and cannot overwrite those loaded banks.

Safe refusals are an interim bound. Broad P4 remains incomplete: explicit inspected
recovery/rollback preserving original state, clone/import identity rebinding,
consistent disk-plus-NVRAM backup/restore, production engine lifecycle binding and
full product/guest qualification still require implementation and evidence.
