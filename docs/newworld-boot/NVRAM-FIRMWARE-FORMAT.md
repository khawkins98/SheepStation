# Explicit new-device virtual firmware format

> **Doc status (2026-10-31): CURRENT.** This page owns formatted genesis. The launch owner now calls `format_new_device` for an explicit pending creation, so the statement below that no launcher calls it is superseded. The module itself is still a pure producer. Overview: [native NVRAM entry doc](NVRAM.md).

This module implements **NewSheep virtual firmware format 1** as a pure byte
producer. It is not an observed Apple factory image, firmware execution, a
runtime initializer, or a repair for [#2681](https://github.com/khawkins98/NewSheep/issues/2681). No launcher, OF API, native service,
flash device or durable store calls it. Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681).

`ns_nvram_firmware::format_new_device` requires an explicit caller attestation
of `CreationContext::new_device`, format version 1, and exactly 16384 erased
(`ff`) bytes. It constructs bank A and leaves bank B erased. It has no filesystem
access and cannot infer permission from missing, invalid or corrupt files.
Existing, unknown, recovery, interrupted-creation and update contexts are
refused. Every refusal preserves input and output, including aliasing. Passing
an enum is not proof of provenance: a future owner must establish new-device
creation authority independently. The durable bridge's raw-byte `initialize`
interface does not establish that authority.

The runtime compatibility target remains universal Mac OS 9.2.2 with its
media-supplied v02.28 ROM and shipping hybrid declining guest VM activation.
All runtime acceptance is **UNMEASURED**. v02.27, OldWorld and VM-on remain
separate arms; this module changes no defaults in any arm.

## Source contracts versus virtual policy

The source-supported consumer contracts are:

- Exact v02.28 Core99 plugin: 8192-byte logical bank, signature `5a`, end-around
  CHRP checksum over its first 16 bytes excluding byte 1, big-endian Adler at
  offset 16 over `[20,8192)` with seed 1, generation at offset 20. Selection
  prefers bank A on equal returned generations. The public Apple OS X
  controller differs on ties; it is not substituted for the classic client.
- Exact v02.28 Trampoline: scan from logical offset zero, advance by CHRP
  length times 16, find `a0`/`APL,MacOS75` or create it in a suitable `7f` free
  partition. Thus OF must expose the metadata header too. A whole-bank metadata
  extent can pass native validation while hiding all later partitions.
- Public Apple Core99 header declares 32 bytes of metadata, including two
  reserved words. Public OpenBIOS implements CHRP common/free formatting.
  Neither proves the exact original Apple factory layout proposed here.

Pinned source identities and interpretation:

| Source | Identity and relevant contract |
|---|---|
| Exact v02.28 Core99 executable | SHA256 `eabb98707a7492002493b498052e492ccbc231428e2adf9a536841669a807e7a`; validator `+1f4..2b4`, checksum `+10..58`, Adler `+5c..1f0`, select/copy `+338..368`. Original test-only validator/selection transcription, not proprietary executable bytes. |
| Universal v02.28 MacOS.elf | SHA256 `7bae09213870951f44c11b77d915888248e3c5d0247de5c2ca41824cb560c524`; Trampoline checksum `201100..201150`, header writer `201154..201194`, partition scan/write `201314..2015e0`. Retained offline disassembly, no live capture. |
| [AppleCore99NVRAM](https://github.com/apple-oss-distributions/AppleCore99NVRAM/tree/ca05d4d280817c2d097a4b24762076a57c601d8d) | Revision `ca05d4d280817c2d097a4b24762076a57c601d8d`; header SHA256 `6279ca2be539a7da69aabb1192f5799955786ad7ae91785a39a887e99e66fb54`; cpp SHA256 `d21699dbf949cdcf0b9ab2c1a7b2c94980d9b52604ff64acb1db294f932615b6`. Full bank read/write, metadata/checksum contracts; not a factory constructor. |

The retained G1/G5 source report and manifest live at
`/Users/Shared/macemu/dumps/nvram-g1-g5-review-20261028/`. OpenBIOS's public
`packages/nvram.c` supplies a precedent for allocating `common` with extent
`0xc10`; that size is a chosen policy here. Its invalid-state auto-zap behavior
is deliberately not adopted. QEMU formatting/snapshots and its current label
defect are not authentic user-persistence references.

Format 1 makes these explicit NewSheep choices:

| Bank A bytes | Contents |
|---|---|
| `0000..001f` | `5a`, CHRP length 2 (32 bytes), label `NewSheep` zero-padded to 12, Adler, generation 1, reserved words zero |
| `0020..0c2f` | `70`, length `c1`, label `common` zero-padded; remaining bytes zero, representing an empty environment |
| `0c30..1fff` | `7f`, length `13d`, label `free` zero-padded; remaining bytes zero |
| Bank B `2000..3fff` | All `ff` |

All header checksums are computed, not copied. Format 1 is an API/policy version,
not the host store version or its layout ID. There is no claim that a consumer
can identify this policy from a proprietary signature. A future creation record
must retain the selected policy/version separately. The module supplies no
firmware environment assignments, `APL,MacOS75` partition, PRAM/default image,
`NuMc`, colour, or native service return. Neutral padding is a declared virtual
firmware choice, not an Appearance repair.

## Finite offline controls and their limits

`test_nvram_firmware_format` uses an independent exact-v02.28 native validator,
including seed/domain/checksum and bank selection. A low-bit flip at every byte
in the constructed bank is rejected. Tests check the whole 16 KiB complement,
empty environment/free payload, deterministic generation, and erased bank B.

A separate test-only bounded Trampoline transcription covers the valid-header
scan/free-partition writer: reads at `0,20,c30`, creates `APL,MacOS75` at `c30`
(total `510` bytes), leaves payload offset `c40`, and writes a remaining free
header at `1140` of length `ec`. It checks header checksums, the exact two
16-byte write spans and all unaffected bytes. Repeating the scan finds the
new partition without further writes. This is an algorithm fixture, not ROM
execution or guest-authored runtime acceptance.

Negative controls show all-FF takes fallback `1400`, and whole-bank metadata
length hides the free partition despite a valid native checksum. Zero length,
short/overflowing extent and invalid checksum stop the bounded test harness;
**that stop is not claimed as the real ROM's invalid-header behavior**. Its
invalid-header repair branch is outside the admitted fixture. All malformed
new-device inputs are independently refused by the production formatter.
Existing all-FF/invalid/zero/user-byte inputs cannot grant creation authority.
Interrupted creation is refused separately from update; no crash recovery or
file transaction is implemented here.

Crucially, the simulated Trampoline writes invalidate the stored bank Adler.
The test expects that invalidity. A future firmware bank-commit implementation
must durably update metadata and the selected bank before native cache startup;
this formatter does not manufacture that completion or prove OF/native
coherence. Runtime publication stops until that contract, G1/C2 handle and
fragment lifetimes, and translation-safe device ownership are established.

## Later integration boundary

An owner must distinguish a positively new VM from missing state of an existing
VM, including retained interrupted-creation evidence. It must keep creation
intent, exact candidate, ownership and durable publication separate. This pure
API is not a resumable creation transaction. Existing data, including intentional
black, must never enter a formatter merely because both bank validators fail.
No automatic migration, reset, salvage or output publication is provided.

Before runtime enablement: establish the firmware bank-update contract and
shared logical projection, authentic parcel/native service publication,
exclusive access with guest caches, and real backing-transaction witnesses.
Then run separately authorized per-user Appearance/default/black, authentic
Restart, process relaunch, migration/rollback and product journey acceptance.
A passing format test proves none of those outcomes.
