# Core99 NVRAM: verified client contract and remaining device gaps

> **Doc status (2026-10-31): REFERENCE.** The exact-ROM client contract stays authoritative. Its C1/G1-G6 gap status dates from 2026-10-28, before the accepted wire. The wire closes those gaps only for the declared virtual board, not for historical hardware. Overview: [native NVRAM entry doc](NVRAM.md).

**Status: P2 contract-gap result, Part of [#2681](https://github.com/khawkins98/NewSheep/issues/2681). No device implementation or
runtime acceptance.** This is the bounded C1 investigation under the
[NewWorld NVRAM design](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md#3-route-decision-and-the-smallest-remaining-contract).
Retire the integration-gap status only when the applicable source contracts and
implementation acceptance below have their own receipts. Keep this file as the
exact-ROM contract; the design continues to own architecture, staging and acceptance.

Target: universal Mac OS 9.2.2 installer and its v02.28 ROM, shipping hybrid
policy declining guest VM activation. Base: fetched `origin/main`
`cf09c6b76a7e20f1c2626bafe833e81817112122` (PR [#2704](https://github.com/khawkins98/NewSheep/issues/2704)). P1 PR [#2705](https://github.com/khawkins98/NewSheep/issues/2705) is a
separate opaque-store change, not an input or dependency of this investigation.
No P1 files, runtime source, launcher, default or ROM bytes change here.

**Decision: C1 remains incomplete.** The client algorithm is much better bounded
than the physical device. An integrated native device still needs
translation/ownership, status scope and interruption semantics. A configurable
flash simulator alone would not establish that integration contract. This PR
delivers the finite source record; the explicit virtual-device choice below
allows an isolated chip model to proceed without claiming historical fidelity.

## Sources and reproducibility

VERIFIED below means a fact checked in the named source or retained artifact,
with that source's scope. It does not turn a static client decode into observed
hardware behavior. INFERRED marks a requirement derived from that client;
UNRESOLVED means the input needed to select an implementation is absent.

New maintainer-local evidence root:
`/Users/Shared/macemu/dumps/nvram-p2-contract-20261028/`.
`public/manifest.json` pins the two newly retrieved public files;
`retained-manifest.json` pins the existing case inputs. Proprietary PEFs,
disassembly and firmware bytes remain outside Git. References are Tier 2 under
[donor policy](../../CONTRIBUTING.md#sources-and-donor-policy); no source port,
APSL implementation, proprietary bytes or initialized image is contributed.

| ID | Primary input / revision | SHA256 / scope |
|---|---|---|
| A1 | Apple [Core99NVRAM.cpp](https://github.com/apple-oss-distributions/AppleCore99NVRAM/blob/ca05d4d280817c2d097a4b24762076a57c601d8d/Core99NVRAM.cpp), revision `ca05d4d280817c2d097a4b24762076a57c601d8d` | `d21699dbf949cdcf0b9ab2c1a7b2c94980d9b52604ff64acb1db294f932615b6`; public IOKit client, not classic v02.28 |
| A2 | Apple [Core99NVRAM.h](https://github.com/apple-oss-distributions/AppleCore99NVRAM/blob/ca05d4d280817c2d097a4b24762076a57c601d8d/Core99NVRAM.h), same revision | `6279ca2be539a7da69aabb1192f5799955786ad7ae91785a39a887e99e66fb54`; constants and candidate IDs, not installed-chip identification |
| R1 | `i2681-producer-20261028/nvram-flash.pef`, exact media ROM plugin | `a7f6b671212fd7a98526c1fdd7675211a55ff75df50d7fa2a9448a94d4ceb99b`; 2780 bytes, executable 2172 bytes at PEF file offset `0x80` |
| R2 | R1 executable, independently checked against retained decode `i2681-astra-review-20261028/flash-independent-disasm.txt` | executable `eabb98707a7492002493b498052e492ccbc231428e2adf9a536841669a807e7a`; decode `84254ca9f4b4f7b4cf45be2bb83eff14e118b3f8ba89553704b27a821fac5e9d` |
| R3 | Producer `parcels` and `parcel-census.txt` | container `ba31fe8a49eef11a1c40f6dbf8c5045aa226a8ccda2f9ab008ed822006a93722`; census `7741f325355def27e52a9119b127d5b36382bde585b3e6301a15e4c0459d5c72` |
| H1 | History report and index, read before public research | hashes match [design section 9](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md#9-history-integration-record): `27f74347...b300`, `ff13f139...10a` |
| Q1 | Astra `oracle5-followup/REPORT.txt` | `a90a3a55fda90bc9b8d3b3216848e0e51c5e77415a4595d53dc2b9a941295ae4`; rejected native reads, not flash acceptance |
| O1 | Round2 `OFFLINE-OWNERSHIP-REVIEW.md` and `offline-review-manifest.json` | `7219644930feda4cb3a7f4c7a4b496ac86a69783b2e3d03bbb8beabdb615236c`, `5c572d042447109c910676760da903e9bf12702a248080c06fdef25f20596232`; independent unresolved resource ownership |

The original media ROM identity in producer `rom-identities.json` is SHA256
`1cddc81677f7cfff75cc6a341452e62e83cc26bdadb3b9a81118689a5499e085`.
R2 offsets below are executable-section-relative, not physical addresses.

Retained public examples were reread without promoting their moving URLs to
revision pins: [OpenBIOS drivers/macio.c](https://github.com/openbios/openbios/blob/master/drivers/macio.c)
content SHA256 `6779770bf73cf77d40c7d4bd2622efddd5f672bdc945693782f977ab26ccec94`,
and [QEMU hw/nvram/mac_nvram.c](https://github.com/qemu/qemu/blob/master/hw/nvram/mac_nvram.c)
content SHA256 `cf630d3ca522f17f1eaf40a6cd53c84224d93470aa727d91fa4daa7da021bab8`,
from Astra `upstream/manifest.json`. Their historical upstream revisions are
UNRESOLVED; those files are content-pinned examples, not the installed oracle's
build provenance. Additional Linux source retrieval encountered HTTP 429 and
supplies no new pinned implementation input here. Public search results alone
were not used to settle hardware facts.

## Discovery, addressing and ownership

| Boundary | VERIFIED source fact | What remains UNRESOLVED |
|---|---|---|
| v02.28 parcel | R3 record 19, container `0x20ce0c`, next `0x20d680`, type `prop`, flags `0xc`, contains `nvram,flash`, `nvram` and `driver,AAPL,MacOS,PowerPC`. R1 identifies Core 99 NVRAM Plugin. Retained same-ISO QEMU execution matches all 2172 executable bytes. | Full parcel match precedence and exact NameRegistry entry/property publication on NewSheep. A string in a parcel is not an installation witness. |
| Native plugin input | R2 init `+2b8..37c` allocates a shadow then uses literal bank offsets; it does not fetch CUDA's `AAPL,address`. | The selected carrier's registry ID, property types/lengths, ownership/lifetime and ROM registration chain. Do not substitute CUDA's property key. |
| Hardware tree | Tracked [PowerMac3,1 corpus](../../SheepShaver/tools/oracle-corpus/of-devicetree-powermac31-ofctl.json) records raw root `/nvram@fff04000`, compatible `nvram,flash`, `#bytes=0x2000`. Its mac-io path is a remapped audit key. | This one unit's path and logical size do not prove v02.28 native translation, two-bank physical extent or chip identity. |
| Current product tree | Base `openfirmware_ci.cpp:2602..2604,3423..3424` creates mac-io child nvram with name/device_type and chosen ihandle, without flash compatible/backing. | A consistent replacement topology and native carrier. The old Sawtooth/CUDA source comment is not primary evidence for it. |
| Native effective addresses | R2 validation/copy forms `0xff004000` and `0xff006000` by adding `-0x01000000` to `0x4000/0x6000`; bank-relative byte offsets are contiguous. | Shipping EA-to-PA mapping through admitted BAT/page/real-mode contexts, aliases, permissions, and selected device owner for the whole span. |
| Oracle native ownership | Q1 positively records 8194 rejected one-byte reads, including both signatures and every byte of the selected bank; first copy EA=PA. | No functioning flash owner or native successful write/flush/reload in that oracle. Its RAM label has a separately verified classification defect. |
| Firmware byte interface | Retained OpenBIOS `macio_nvram_get/put` uses `i << shift`; NewWorld shift is fw_cfg-selected 0 or 1, legacy 4. Firmware works through its own logical buffer. | Apple's firmware logical view, active-bank projection and transactional update/exclusion contract matching the selected classic plugin. No authority to use stride 2 on the native bank interface. |

The failed CUDA `f3060000` publication collided with OpenPIC. The later
`fff04000` experiment reached RAM through DBAT. Neither is a candidate physical
map. In particular, `ff004000` and `fff04000` are different numbers; similar
suffixes are not an alias proof. Registration must be checked after translation
and owner selection, with independent RAM/PIC/ROM controls, rather than by a
missing device-handler log or a QEMU plugin classification label.

## Exact v02.28 bank algorithm

These are VERIFIED client-code properties from R2. They define what a future
offline *client algorithm* fixture can test; they do not specify silicon.

| R2 offsets | Bounded behavior |
|---|---|
| `+1f4..2b4` | Check byte 0 for `0x5a`; copy 16-byte header using word loads, zero checksum byte 1 in the copy, compute byte end-around-carry checksum and compare. Compare stored big-endian word at `+0x10` with Adler over bytes `[0x14,0x2000)`. Return big-endian generation at `+0x14`, or zero on validation failure. |
| `+10..58`, `+5c..1f0` | Header arithmetic preserves the end-around carry, including a final carry. Adler starts at 1, uses modulus 65521 and chunks of at most 5000 bytes. Generation is covered by Adler; the Adler word itself is excluded. Header length/name bytes participate in the header checksum, but this validator does not independently enforce their meaning or parse partitions. |
| `+2f0..338` | Compare validator results **unsigned**; select B only when B is greater, otherwise A. Equal generations, both invalid, and valid generation zero versus invalid zero all tie toward A. This does not mean both-invalid contents have become valid. |
| `+338..368` | Copy all 8192 bytes of the selected area into allocated RAM shadow even after both validators return zero; return init success. Allocation failure is a separate error. There is no factory image construction in this function. |
| `+3d4..440`, `+7ac..7d0` | Read/write copies use shadow; reported logical size `0x2000`, mode 1. Cache success is separate from a physical read or commit. Bounds enforced by the surrounding native service must be reviewed separately before exposing callbacks. |
| `+6e8..754` | Recompute Adler and compare with the shadow's stored Adler; if equal, return success without a flash update. Otherwise increment tracked 32-bit generation, write shadow `+0x14`, recompute and write Adler `+0x10`. This path does not synthesize signature/header checksum/defaults. |
| `+758..794` | Erase next area, program/verify it, propagate failure; swap current/next offsets only after both report success. Generation/shadow changes occur before I/O and are not rolled back by this failure path. |

**VERIFIED comparison, not substitution:** A1 `start` chooses B on a tie; R2
chooses A. A1 `sync` compares the entire shadow/current area and recomputes the
header checksum; R2's flush tests Adler equality and updates generation/Adler.
Consequently copying A1's algorithm would change the exact-ROM contract.

**INFERRED boundary consequence:** unsigned generation ordering is not serial
number arithmetic. Incrementing `0xffffffff` wraps to zero in the ROM's word
store, while an older high-generation valid bank still wins a subsequent init.
Neither source supplies a wrap-recovery policy. A generation-zero valid bank
also shares the validator's zero result with invalid data. Tests must preserve
these ambiguities rather than invent a host repair, saturation or half-range rule.

## Commands, status, failure and timing

| Requirement | VERIFIED client/source behavior | Device fact still needed |
|---|---|---|
| Geometry | R2 addresses two 8192-byte areas; A2 agrees on size and offsets A=0, B=`0x2000` relative to a mapped provider. A2 also declares map size `0x8000`, not merely two areas. | Complete chip capacity, erase regions, address decode and aliases outside the NVRAM areas. The unused map-size constant is not proof to register 32 KiB. |
| Chip / bus | A2 lists Micron manufacturer `0x89`, device `0x98/0x99`, Sharp `0xb0/0x4b`, identify command `0x90` and ID addresses 0/1. R2 programs with byte stores, validates headers with word loads, and copies with byte loads. | Which chip/revision/top-or-bottom boot arrangement is installed; physical bus width/lane wiring, endianness, permitted widths/alignment, and identification response. Candidate IDs are not a selected identity. |
| Erase | R2 `+540..5d0` writes `0x20`, synchronizes, writes `0xd0` to target area start, polls, resets read mode, then verifies every byte is `0xff`. | Actual sector boundary, command-address acceptance, busy duration, erase-suspend/reset and interrupted erase contents. Verification of erased polarity does not define initial/power-on image. |
| Program | R2 `+614..6e4` issues byte `0x40` then data at each target byte, synchronizing and waiting after each. Success restores read mode and compares all bytes. Failure also restores read mode before returning. | One-to-zero restrictions, forbidden programming behavior, protection/voltage errors, malformed sequence behavior and partial program interruption. |
| Status scope | R2 `+444..504` always reads byte at EA `ff004000`; completion bit `0x80`, error mask `0x38`. Erase/program read-mode reset `0xff` also goes to bank A even while B is the target. A1 instead polls/resets its target area. | Whether command/status/reset state is chip-wide, bank-local or address-dependent, and which addresses expose array/status while busy. This is a critical unresolved difference. |
| Status names | A2 names `0x08` voltage, `0x10` write, `0x20` erase, `0x30` sequence errors, `0x80` completion; defines `0x70` as write-confirm. | Error latching, clear-status `0x50`, explicit status-read `0x70`, reset-in-flight and invalid-command semantics for the selected chip. A constant's name alone is not a command transition specification. R2 does not issue `0x70` in the decoded erase/program paths. |
| Time | R2 polls through imported UpTime / AbsoluteDeltaToDuration with a positive bound `0x1388` (5000) and a negative-duration bound, returning `-0x96f` on its timeout path and `-0x25c` on status error; verify mismatch returns `-0x54`. A1 explicitly has no timeout in its polling loop. | Authoritative Duration ABI/units plus selected-chip maximum/typical operation times and reset/power-loss behavior. A client's wait bound is not a flash completion latency or permission for immediate success. |

The client sources alone identify neither a complete chip contract nor its
association with the historical board. Do not derive a historical installation
from similar opcodes or the first candidate ID. The declared route below uses
an additional primary datasheet for an explicit virtual-device choice.

## Declared virtual-device route

NewSheep selects a virtual **Micron MT28F008B3 bottom-boot x8** device using
Q10.fm Rev. E 6/04 EN, document `09005aef81136a91`. The primary
[Micron datasheet](https://media.digikey.com/pdf/Data%20Sheets/Micron%20Technology%20Inc%20PDFs/MT28F%28008%2C800%29B3.pdf)
is pinned by SHA256
`78b5a52b5ab9a18a9515f6a21b17fe0a34acc3a2bb783e4c6cb0850a657fffb0`.
Figure 3 gives the bottom-boot byte-offset parameter blocks at `4000..5fff`
and `6000..7fff`; table 3 identifies manufacturer `89`, bottom variant `99`.
The status and command sections specify shared status/read-array modes across
that chip. This is an explicit emulation choice, not proof of the part installed
in a historical Sawtooth or of the ROM's physical address decoder.

An isolated chip-relative implementation can therefore proceed from this selected
part's specification. It must declare supply/protection, command completion,
virtual timing and interruption policy, test the real geometry, and distinguish
`ff` read-array from reset-pin/power interruption. It must not manufacture an
initial valid bank, default settings or analog corruption bytes. No chip model
or guest publication is implemented by this documentation change.

Historical BOM and wiring evidence is required for historical-fidelity claims,
not for selecting a documented virtual part. G2 still blocks CPU mapping and
registration; G1/C2 block native publication/lifetime; G5 blocks coherent firmware
integration. None of those is a prerequisite for the pure chip-relative model.
A declared virtual-board decoder change requires explicit ownership and regression
controls; it cannot silently replace RAM, ROM or PIC or masquerade as a discovered
historical address alias.

## Finite missing-fact checklist

Each row needs an explicit answer and source/revision/hash at the integration
boundary it owns. Isolated chip work uses the selected virtual-part contract;
G1/G2/G5 do not block that standalone implementation. These are evidence
requirements, not proposed live captures or permission to retry the earlier platform-blocked operation.

| Gap | Required primary fact | Work it blocks |
|---|---|---|
| G1 | Exact v02.28 parcel matcher, matching precedence, native NameRegistry carrier/property schema, registration/lifetime and service dispatch ownership. | Publishing the ROM plugin or claiming native install fidelity. |
| G2 | Selected-board native EA-to-PA mapping for A/B, CPU modes/aliases/permissions, decoded physical extent, and independent ownership against RAM/ROM/PIC. | Any MMIO map and an ownership regression fixture with authoritative expected results. |
| G3 | Selected virtual part/revision, declared bus adapter, erase geometry, read/program widths/alignment/range and chip ID. Historical installed-part/wiring association remains unknown and is needed only for historical-fidelity claims. | The chip model uses the selected Micron specification; its CPU bus adapter needs separately declared/tested access rules. |
| G4 | Selected virtual chip's status/read/reset scope, all accepted command sequences, error latching/clearing, protection, busy timing, reset/suspend and power-interruption effects. Explain R2's bank-A polling/reset for bank-B commands. | Command/status/reset and interrupted erase/program assertions; honest failure and completion reporting. |
| G5 | Firmware logical-byte-to-bank projection, bank-update transaction, partition interpretation and OF/native exclusion/invalidation phases for this board/ROM. | A coherent OF adapter; no independent seeded logical copy or copied QEMU factory image. |
| G6 | Qualified native write -> authentic flush -> hardware completion -> fresh reload evidence for the same admitted route, plus first guest factory writer/invalid-bank recovery ownership. | Promoting model results to factory/default or persistent guest acceptance. G6 is subsequent runtime qualification, not a reason to block P1's opaque offline store. |

G1-G5 describe separate integration contracts; G3/G4 can use the selected virtual
part with explicit modeling policy. G6 is a later acceptance gap. No retained QEMU
result closes G2-G6. Lavender Finder, service linkage and equal host files do
not establish them. O1's missing resource lifetime/first-copy inputs are a
separate unresolved runtime issue, not a flash geometry source.

## Supported offline work and future completion boundary

The source supports a separately scoped **ROM bank-validator/selection/flush
algorithm fixture** using synthetic asymmetric inputs, without claiming a
device. It can cover the exact checksum domains, big-endian words, equal/zero/
invalid bank selection, generation wrap, shadow-only writes, unchanged-Adler
skip, and failure before bank swap. Such a fixture must not admit a production
layout or supply a valid initial bank to a guest. It is a possible successor,
not an implementation included or tested by this gap-doc PR.

Offline chip tests may proceed now under the selected Micron contract. Combined
client/device tests must cover invalid and both-invalid banks,
status/reset/error sequences, erase/program interruption at each boundary,
width/alignment/range controls, generation/checksum boundaries, and independent
translation/ownership controls. They must distinguish guest-algorithm bank
selection from the device's physical bytes and from P1's host-envelope sequence.
Old valid banks remain byte-preserved according to the selected chip contract;
the host never makes an invalid bank valid as recovery policy.

Pending work must have explicit ordered identity and completion states. Capture
an immutable operation under the device lock, schedule execution outside MMIO/
fault locks, perform durable host I/O on the safe executor, then publish the
matching result under the lock. No guest success may be fabricated before the
contract's completion point. Distinguish command acceptance, silicon completion,
host replacement, and durable acknowledgment; interruption between them must be
tested. Scheduling deadlines, status visibility and reset cancellation must
follow the selected specification and explicit virtual policy under G4. P1's
API can be adapted later without changing its opaque-store files in this phase.

This investigation used source and retained offline evidence only. No new guest,
debugger, live instrumentation, capture retry, host replacement service, guest
firmware publication or MMIO registration was performed. Factory colour,
intentional black preservation, Appearance changes, authentic Restart and
process stop/start persistence remain UNMEASURED. Build/offline gate receipts
for this documentation tip belong in the PR and local evidence root; they are
regression checks, not flash-model acceptance.
