# 512 MiB NewWorld RAM feasibility spike

2026-11-16; source base `5676943dd70fd82e816eb49915164c4ca35667b4`.

**Correction from subsequent runtime qualification:** the synthetic adapter below
is retired. A fresh, lease-bound 256 MiB capture at the live CAFPM entry
`00f1f3b8` shows original callers `4800ced5`/`4800ce51` at `00f124e4`/`00f12568`,
and an empty `00f0d600` stub. The real Trampoline expands an original kernel from
the compressed source container, separately from the sealed compatibility
aperture. The guest already produces its own PageMap before CAFPM. Thus the
earlier premise that extending this adapter was a runtime prerequisite is
**withdrawn**; the byte-fit result remains only an offline design observation.
The active qualification packet is
`/Users/Shared/macemu/dumps/ram512-qualification-20261116-154802/`, particularly
`control-original-cafpm/checkpoint/` and `pre-cafpm-summary.json` beside it.
Two preceding stub-entry checkpoints were unmeasured; their absence alone was
not used as evidence. No 512 MiB support follows from the 256 MiB capture.

The sections below preserve the initial feasibility record and its original
limits; the adapter-specific next-step proposal is superseded by this correction.

**Qualified bounded implementation.** 256 MiB remains the default.
The candidate admits exactly 512 MiB on v02.28 / Coherent Memory / guest VM off /
real Trampoline. SiliconSheep offers the larger choice only for an installed,
native-separate Mac OS 9.2.2 Mac with its disk's own ROM, and refuses incompatible
settings and launch combinations. The installer stays at 256 MiB.

## Runtime contract and qualification

Red-team hardening also refuses 512 MiB if actual Trampoline placement, parcel
staging or toolbox publication fails after configuration admission. The host-only
`tools/test_ram512_handoff.py` executes the production refusal wrapper and Unix
execution boundary with the real quit latch: every failed preparation combination
must set fatal status 78 and execute no guest stub. Successful 512 MiB and all
256 MiB combinations are controls. Structural assertions join the initializer's
failure owners; this test does not execute the full initializer or a guest.
Launch checks use effective caller ROM provenance, and memory-mode setters share
storage custody with RAM changes. Focused Rust tests cover caller overrides and
contending setters, including direct acceptance-CLI calls.

The real Trampoline's raw 512 MiB banks were captured before NanoKernel entry:
`[0,00c00000)`, `[00e58000,00eff000)`, `[01000000,01181000)`,
`[01184000,20000000)`, with the original kernel subsequently subtracting its
`0x4000` offset. Exact v02.28 allocation arithmetic predicts HTAB `1fc00000`
(size `00400000`), KDP `1fbfe000`, and usable top `1f7c3000`; the first live
512 MiB installed boot independently matched these values. The host publishes a
matching `0083d000` reserve. It supplies no synthetic PageMap and adds no 512 MiB
legacy alias. The 256 MiB alias and reserve stay unchanged.

Maintainer-local qualification originals:
`/Users/Shared/macemu/dumps/ram512-qualification-20261116-154802/`.
`installed512-first` reached Finder and authentic POWERDOWN with clean DSErrCode
on v02.28 / VM off / private clone of
`macos922-productivity-photoshop701-appleworks62.dsk`, native NVRAM off.
`candidate512-checkpoint` captured guest-produced two-segment PageMap descriptors
`0000ffff/dd000c7e` and `0000f7c2/ed000c7e`; the second words encode FreePageList
pointers, **not physical RAM bases**. The offline prototype below is retired.

The mandatory-stop producer diagnostic `NS_NW_RAM512_PRODUCER_ONLY=1` captures
raw Trampoline input and exits 78 before executing the kernel. Its receipt is
not boot evidence. Runs at guessed compatibility-stub PCs yielded no capture
and are retained as VOID, not negative geometry evidence.

**VERIFIED:** v02.28 / guest VM off / Coherent Memory / private clones of
`macos922-import-source.dsk`, with an ordinary HFS data-volume graft for the probe.
The interleaved C1/T1/C2/T2 sequence used one loaded binary ID:
`macho-loaded-v1:6da9c826342ad0c3194b5fe14a09340e5023564240f7fa5b88c7a181151dbe37`.
C1 and C2 (256 MiB) reached Finder with clean DSErrCode and authentic shutdown.
Both 512 MiB runs allocated 288 MiB, wrote and reverse-verified all 75,497,472
words, reported zero mismatches and matched independently calculated host hashes.

| Artifact | Native NVRAM | Fresh nonce | Guest allocation | Independent digest |
|---|---|---|---|---|
| `final-T1-r3` | Off | `d24416cb624b6426` | `093cdee0..1b3cdee0` | `2185d1e7` |
| `final-T2` | On | `cde259bc2f32c0b1` | `093ce040..1b3ce040` | `cd76edd3` |

A complete guest Process Manager census first bound the probe's APPL/NSHP
identity; two fresh complete censuses then showed it absent, with the same Finder
surviving, before shutdown. Receipts were extracted only from stopped private
media. Guest Gestalt independently reported `20000000` physical bytes. These
are capacity/data-integrity results, not timing or performance claims.

T2 then changed Appearance's highlight colour to Green (`ccccffff6666`), issued
Finder Special > Restart, and retained the colour across the authentic RESET /
old-process exit 75 / successor READY sequence. The exact lease-bound emulator
PIDs were `79976`, `2997`, then `47765` for cold relaunch. All three published the
qualified 512 MiB Coherent/VM-off scope and live usable top. Both post-Restart and
cold-relaunch reads showed Green and DSErrCode `0000`, followed by authentic
POWERDOWN and exit zero. A separate stopped native-bank reader selected a valid
bank containing the same Green value; the monitor reported no identity errors.
Recorded emulator and wrapper PIDs were absent after cleanup.

## Retained invalid attempts and corrections

Workload harness refusals do not establish RAM failure or success. One early
harness attempt (`workload-c`) passed the shared test system directly instead of
cloning it: its source immutability claim is withdrawn; it shut down, and later
attempts require explicit private clones. No source bytes were reverted to hide
those guest writes. The ATA-slave attempts did not establish a mounted probe volume; Finder opened
the registration desktop shortcut, and these attempts never launched the memory
probe. A device-0 data-volume graft then positively appeared in the guest VCB
queue (`workload-h`), but the separate File Manager listing diagnostic did not
reply. Its cleanup required diagnostic termination. A later attempt was
unlaunched behind another workspace's exclusive host lease. None is high-memory
acceptance. The corrected acceptance driver required a live mounted-volume witness and a
reviewed desktop screenshot before navigation. An initial review timed out with
no Open sent. Another driver wrongly inferred completion from a background
`[APP] Finder` transition: its own POWER-RECEIPT showed shutdown requested while
`RAM512Probe` was active. That run is inconclusive, not a RAM failure. The final
driver replaced that inference with complete nonce-bound Process Manager censuses.

The guest-native probe allocates 288 MiB in its own application heap, fills every
word with an index/nonce pattern, then verifies the complete range in reverse.
Acceptance requires a fresh 64-bit input token, the independently computed host
digest, an allocation extending above 256 MiB, all 75,497,472 words checked, zero
mismatches, and stopped-disk receipt extraction after authentic shutdown. Receipt
unit tests are synthetic parser controls, not guest execution proof.

## Historical QEMU feasibility evidence

The initial offline study did not launch NewSheep. Its adapter/scratch prerequisite
interpretation is withdrawn by the runtime correction above; its QEMU captures
remain useful reference geometry, not product acceptance.

The measured reference is QEMU mac99 / 7400 / universal 9.2.2 installer ISO /
media-supplied v02.28 / 256 or 512 MiB / no disk / no network. Its guest VM policy
was not authenticated against the product arm. OpenBIOS and QEMU device/firmware
topology differ from NewSheep; their banks cannot authorize our memory mappings.

Maintainer-local originals are retained at:

```
/Users/Shared/macemu/dumps/ram512-spike-20261116-152105/
```

The ISO SHA-256 is
`ba65d1ec2d6a3892233fabb555ca4ede7ff02156e5c671117d5a5d5ed440189d`.
The live NK version word at physical `00f10004` was `0228000c` in the physical
captures. Each run used a shared boot token, unique directory/PID/socket receipts,
and a read-only CD; the reviewed rig owned cleanup. All four rig exits were zero,
the source content hash remained unchanged, and every recorded QEMU PID was absent
after cleanup. Rig success establishes capture completion, not guest health.

| Run directory | QEMU PID | Use |
|---|---:|---|
| `q256` | 31540 | Exploratory alias calibration; insufficient physical geometry capture |
| `q512` | 41134 | Three agreeing physical records; inspected Finder screenshot |
| `q256-physical` | 50666 | Three agreeing physical control records |
| `q512-repeat` | 56131 | Three agreeing physical records; repeat 512 reference |

The observer takes snapshots at requested t0+30/35/40 seconds, pausing the CPU
while reading memory and then resuming it. It writes no guest memory. These pause
interventions and shared-host execution exclude timing claims. Logical reads of
guessed aliases, and MMU-off low-memory reads, are **not measurements of Mac OS
globals**; the first calibration run is retained rather than counted as geometry.

For the physical records, KDP was independently matched between SPRG0 and
`(SDR1 & ffff0000) - 2000`, the existing
[KDP rule](../../../SheepShaver/src/include/nk_kdp.h).
`xp` reads `[KDP-20]` to obtain IRP, then reads SystemInfo at `IRP+dc0` and
the bank table at `IRP+df0`. Repeated samples agree within each retained physical
run; the two 512 runs also agree with each other.

| Field | 256 MiB QEMU | 512 MiB QEMU |
|---|---|---|
| SDR1 | `0fc0001f` | `1f80003f` |
| Physical KDP | `0fbfe000` | `1f7fe000` |
| SystemInfo physical bytes | `0fffc000` | `1fffc000` |
| SystemInfo usable/logical bytes | `0fa23000` | `1f7c3000` |
| SystemInfo hash-table bytes | `00200000` | `00400000` |
| Configured capacity minus usable | `005dd000` (5.86 MiB) | `0083d000` (8.24 MiB) |

**VERIFIED at 512 MiB on this oracle:** the reserve is not the current NewSheep fixed 4 MiB
fallback or its measured 256 MiB reserve. The 512 oracle banks are
`[00004000,00c00000)`, `[00e58000,00eff000)`, `[01000000,1fee4000)`,
`[1fee7000,20000000)`. These are reference observations, not a proposed host alias.

## What the source establishes

**VERIFIED by exact v02.28 decoding:** CAFPM loads the segment-relative page index
with `lhz` at `5031f41c` and page-count-minus-one with `lhz` at `5031f424`.
`5031f578..584` forms the segment-relative address and length; `5031f448`
advances to the next 256 MiB segment. Writing `0001ffff` into the existing first
word would encode page index 1 and count `ffff`, not 512 MiB.

The decoded NK image hash was
`fd0014bd12ee466a6b89725044ac225666a67ef86f4f5fa50abc470ac08b505e`;
`exact-v0228-cafpm-disassembly.txt` preserves the checked instructions in the packet.
The [current sealed adapter](../../../SheepShaver/src/include/rom_compat_plan.hpp)
populates only SegMap0 and marks segments 1–15 empty.

[prototype.json](prototype.json) contains the **retired, non-executable design**, with its
required derived CAFPM branch deliberately missing. Two populated segments and a
14-iteration store loop fit in 34 instructions (`0x88` bytes), retaining the
CAFPM call at word 30. Capstone independently decoded the non-call words, including
the loop target; its listing is retained as `prototype-disassembly.txt`.
CTR is saved and restored before CAFPM and no CR-setting instruction is introduced.
This proves byte capacity and the intended loop shape only.

The design adds scratch at `KDP+914..917` and descriptor storage at `KDP+938..93f`.
Exact-family ownership, indirect users, and the caller's scratch-register contract
are **UNDETERMINED**. Lack of direct references in a binary scan cannot prove those
locations are free. The prototype must not be installed as a ROM patch. Its proposed second-word
physical-base interpretation is withdrawn: the live guest encodes FreePageList
pointers there, as the runtime capture above demonstrates.

Reference semantics were also checked against
[powermac-rom NKAddressSpaces.s](https://github.com/elliotnunn/powermac-rom/blob/4de6504b9c9bfa966490a409dc70f7b98e8eae42/NanoKernel/NKAddressSpaces.s)
and [NKInit.s](https://github.com/elliotnunn/powermac-rom/blob/4de6504b9c9bfa966490a409dc70f7b98e8eae42/NanoKernel/NKInit.s),
which iterate banks and split free-page mappings across segments. The
[builtin allocator](https://github.com/elliotnunn/powermac-rom/blob/4de6504b9c9bfa966490a409dc70f7b98e8eae42/NanoKernel/NKBuiltinInit.s)
documents the HTAB-size transition above 256 MiB. These are reference sources;
the exact-family decoded instructions carry the narrow descriptor claim.

## Qualification boundary

The producer contract and usable-top calculation above replace the earlier
proposal to extend the compatibility stub. No adapter scratch is needed, and the
retired prototype must not be installed. The required acceptance boundary is actual high-memory data integrity and
authentic lifecycle, followed by branch-tip gates and independent review. Finder
alone is insufficient; the completed functional witnesses are recorded above.

Stop and replan if this requires broad CPU/MMU changes, forged guest state,
changed machine/ROM identity, or substantial patch-storage relocation. Keep it
independent of CPU thinning and WP3. This spike does not establish Astra's earlier
1–2 week implementation estimate.

Historical [#1834](https://github.com/khawkins98/NewSheep/issues/1834) and
[#1842](https://github.com/khawkins98/NewSheep/issues/1842) remain 128 MiB research
precedents, not evidence of 512 MiB support. No tracker was created or reopened.

## Reproduce a reference capture

Use a new, short directory under the evidence root; Unix socket paths are bounded.
The observer requires Python 3.11+ and uses the repository's existing QMP client.

```sh
python3 tools/experimental/newworld-ram512/capture_oracle.py \
  --out /Users/Shared/macemu/dumps/ram512-my-new-run \
  --iso /path/to/universal-922.iso --ram-mib 512
```

The capture has a 65-second guest window and bounded shared-token admission.
`result.json` reports custody/capture errors without scoring a boot. Raw samples,
screenshots, rig receipts and, in the final observer, QMP request/reply ledgers
remain beside it. Preserve failed captures. The first three runs predate observer
self-hash and raw-QMP ledger recording; the repeat 512 run records those fields.
The final observer also preserves partial samples if observation or resume fails;
that failure branch was code-reviewed, not injected into a live guest.

## Reproduce the guest integrity witness

The probe is its own source, not a proprietary guest binary. Build it with the
pinned Retro68 image (the build output is ignored):

```sh
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/experimental/newworld-ram512/guest:/src" -w /src \
  ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b \
  sh -lc 'cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake -DCMAKE_BUILD_TYPE=Release && cmake --build build'
cc -O3 -std=c11 -Wall -Wextra -Werror \
  tools/experimental/newworld-ram512/guest/expected_hash.c -o /path/to/owned/expected_hash
```

Prepare a fresh private data volume containing the application and a 16-character
lowercase-hex token in `RAM Probe Token`; no prior receipt may exist. Compute the
expected hash with `expected_hash TOKEN` before launching. Use the existing
`apm.graft_hfs` adapter to append the data volume to a private installed-system
copy, preserving its existing boot partition. Never share the writable image or
read its HFS catalog while a guest owns it. Verify the actual mounted volume and
observe its exact Finder window before opening the application.

Keep the app responsive with its ordinary cooperative event calls. Completion
requires the exact process identity followed by two fresh complete absence
censuses, not CurApName or a Finder title. The maintained census protocol needs
`NS_UI_PROCESS_CENSUS=1` and `NS_UI_PROCESS_CENSUS_GUEST_FULL=1`; unavailable or
incomplete replies are unknown. After authentic shutdown, extract the receipt
from the stopped owned image and validate it:

```sh
python3 tools/experimental/newworld-ram512/receipt.py /path/to/receipt.txt \
  --nonce FRESH_TOKEN --expected-hash INDEPENDENT_HOST_HASH
```

The qualification packet retains the exact preparation and custody controllers,
commands, source snapshots, raw censuses, receipts, bank inspection and failed
attempts. No guest bytes were seeded to manufacture a passing result.
