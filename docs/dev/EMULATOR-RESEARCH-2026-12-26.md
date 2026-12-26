# Emulator research, 26 December 2026

[Current priorities and open decisions](ISSUE-205-ROADMAP.md)

**Keep the Mac OS 9 desktop and accelerate individual services where the guest can verify the result.**
The strongest immediate experiment is a Hosted OpenGL texture test that detects an old frame even
when two captured images match. Use that test to evaluate removing a full-frame copy. The strongest
product experiment is launching an installed favorite inside a running machine.

This builds on the [previous roundup](EMULATOR-RESEARCH-2026-12-25.md) and
[32Silicon experiments](32SILICON-STUDY.md). The baseline is
[SheepStation 48d0daea7](https://github.com/khawkins98/SheepStation/tree/48d0daea7f97e2fa59265537356f2f5089b44d2c).
Some checks cite its immediate predecessor 92fb5a154. The intervening change concerns JIT
pre-scanning and a loop optimization. Recheck CPU experiments on the current build.
No guest, third-party program or GPU benchmark ran in this review. No upstream code was imported.

## Decisions for the next experiments

| Order | Proposal and evidence | What would decide it |
|---|---|---|
| 1 | [Verify the evidence](32SILICON-STUDY.md). The ATI host verifier accepted 79 synthetic inconsistencies. The guest checks metrics independently. | Require all 17 records exactly once, validate their metrics and retain the interrupted-test controls. Keep the existing guest verdict. |
| 2 | [Catch stale Hosted OpenGL frames](EMULATOR-WATCHLIST.md). Combine Zac-OS-9's stale-pair control with [SheepRazor's texture-switch test](GRAPHICS-COMPARISON.md). | Vary frame and window markers, verify all 256 cells and reject swapped windows and a matched pair of old frames. Keep the ATI and Hosted GL runners separate. |
| 3 | [Measure a shorter readback path](GRAPHICS-COMPARISON.md). A 640×480 swap copies 1,228,800 bytes into intermediate storage before conversion. | Compare conversion while the completed buffer is mapped with today's staged path. Retain only if the measured replay improves and clipped pixels, padding, failures and frame order match. |
| 4 | [Check native calls](COMPATIBILITY-BRIDGES.md). Test one guest callback and one pointer-taking GL call. | Verify arguments, restored caller state and page boundaries. Compare static imports with observed calls and time before expanding a bridge. |
| 5 | [Try a per-machine favorite](COMPATIBILITY-BRIDGES.md). Reuse the armed Guest Agent to open or activate SimpleText. | Independently confirm the foreground app and exercise ambiguous names, stale sessions and a second invocation. Keep permission scoped to the current session. |
| 6 | [Challenge JIT assumptions](EMULATOR-FIXTURES.md). Perturb an input considered dead and force a timebase rollover. | A live-branch control must change outcome. A stale high word must fail. Keep floating-point exception policy unchanged. |

Fold upload, staging and fence timings into the existing graphics microbenchmark proposal.
Add a real button and a polling control to the existing long-motion click test. The guest-modal
case is separate because the host can remain focused while the guest game owns the pointer.
[Host and app notes](COMPATIBILITY-BRIDGES.md) spell out the controls. The earlier VM-on
Quake profile predates the [JIT return correction](../BENCHMARKS.md#quake-iii-with-virtual-memory-on).
Use a fresh baseline with the same guest, media, display, VM setting and timed replay.

## Offline evidence

| Check | Observation | Limit |
|---|---|---|
| [Mapped versus staged conversion](GRAPHICS-COMPARISON.md) | 896 matching buffers, 3,149 simulated page splits. A one-byte mutation was detected. | Host arrays only. The SDL mapping lifetime and GPU cost remain unmeasured. |
| [Unsigned-byte upload](GRAPHICS-COMPARISON.md) | 1,024 byte and rounding-mode combinations round-tripped. The floating-point route set the host inexact flag. | Verify host and guest flag isolation before direct packing. |
| [Darling callback masks](COMPATIBILITY-BRIDGES.md) | Seven adapter entries matched. Shifting every argument index by one broke all seven matches. | Consistency between tables cannot prove the guest calling convention. |
| [Executable imports](COMPATIBILITY-BRIDGES.md) | The Ethernet driver exposed six InterfaceLib imports. Three malformed variants were rejected. | One driver fixture. Static imports cannot predict coverage or performance. |
| [Floating-point fixtures](EMULATOR-FIXTURES.md) | Seven sampled Sail-derived system-instruction vectors omitted a pending-exception trap. | Related models share assumptions. Require independent target evidence. |

The fork survey also produced useful negative decisions. Avoid treating the two PowerEmu branches
as independent GPU implementations, counting downstream mac32 commits as a new engine, or applying
an Android filename clamp to an already bounded path. Keep a general Toolbox reimplementation and
guest-backed rendering on hold. Each would introduce ownership and compatibility questions the
narrower experiments can answer first.

## What changed in the fork network

- **New fork, covered locally.** [apikun's Android branch](https://github.com/apikun/macemu/commit/cb86a18a83a47975c34912e14cfe5406d1278aa4) was four commits ahead of kanjitalk755 at scan time. Its ExtFS change clamps long components to 31 bytes. Our [directory and final component paths](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/extfs.cpp#L2995-L3051) already reject 32 bytes or more before conversion. [Rename](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/extfs.cpp#L5333-L5358) checks the leaf separately. Keep rejection, since truncating two names with a common prefix can make them indistinguishable. Christian Bauer's ExtFS file carries GPL-2.0-or-later.
- **Trace moved proposals.** Alexei Svitkine closed [upstream #351](https://github.com/kanjitalk755/macemu/pull/351) and [merged the hot-insert work in his fork](https://github.com/asvitkine/macemu/pull/112). The dynamic refresh work also appears in [his merged #92](https://github.com/asvitkine/macemu/pull/92) after [upstream #347](https://github.com/kanjitalk755/macemu/pull/347) closed. Different heads mean these pairs describe proposals and successors, without establishing identical patches. His [floppy geometry follow-up](https://github.com/asvitkine/macemu/commit/4bbeb591eb4e38c29581217296c16c7266e496b4) builds on cat7. Add eject and remount to the existing disposable-image test so a stale cached size cannot pass. Christian Bauer's sony.cpp carries GPL-2.0-or-later.
- **Keep platform-specific leads separate.** [Silver Dream's BOOTP change](https://github.com/silverdr/kanjitalk755_macemu/commit/f003f24fedda38c13bdf3cf5eff2e71d2c3327a8) concerns the Linux sheep_net driver. In [our receiver](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/Unix/Linux/NetDriver/sheep_net.c#L737-L775), a host-addressed IPv4 reply before ipfilter initialization can reach the filter and be discarded. If maintaining that driver, test one guest acquisition with an unrelated reply as a control. Leave the Apple silicon networking path alone. The driver credits Marc Hellwig and Christian Bauer, GPL-2.0-or-later.
- **Separate similarly named projects.** [AgentiLoop's BeigeBox topic](https://github.com/AgentiLoop/BeigeBox/commit/430369bda829afb62007fbc944882383c22df400) (MIT at root) adds per-processor reservations. It was one commit ahead and twelve behind main. The two-CPU failure does not transfer directly to SheepStation's single CPU. [Brian Peat's beige-box](https://github.com/peatlabs/beige-box/commit/6aa648c16d0cf305c75ae741d3c49134474e0274) (GPL-2.0 at root) broadens a LocalTalk resource patch for Mac OS 8.6. Retain the [ID 0 restriction](https://github.com/khawkins98/SheepStation/blob/48d0daea7f97e2fa59265537356f2f5089b44d2c/SheepShaver/src/rsrc_patches.cpp#L1137) unless a supported 9.2.2 trace shows another ID reaches the affected path.
- **Another independent translator.** [emreugur35's Pi Zero code](https://github.com/emreugur35/macos9rpi/blob/068cbd134d4e8e74dd5094a29babe21b4ee1edb6/src/ppc_armjit.cpp#L2582-L2599) (GPL-2.0-or-later file) randomly inserts a branch that skips a distinctive register update. Use that as a control in the paired condition-register test. It targets ARMv6. SheepStation already generates PPC forward branches.

## QEMU reference boundaries

The pinned 11.0.2 reference stays at [e545d8bb](https://github.com/qemu/qemu/commit/e545d8bb9d63e9dd61542b88463183314cff9482).
We compared path histories against [90f51020](https://github.com/qemu/qemu/commit/90f510207ed9b3dbef2ac81bd89fcbe0e8b07093)
from 1 March 2026 UTC. Master-only commit counts were 65 for hw/ppc, two for hw/intc/openpic.c,
six for hw/misc/macio and 102 for target/ppc. One hw/ppc commit appeared only on the stable side.
Merge commits and unrelated boards are included. These are hash differences, not counts of new behavior.

Before comparing interrupt or input traces account for Kirill A. Korinsky's
[masked OpenPIC interrupts](https://github.com/qemu/qemu/commit/2c87618bcc39894477944c7cf5a25d2ccdad5cbc),
[ADB reply byte](https://github.com/qemu/qemu/commit/b533b1aa451b03a0bd0aa9caeca53ea149db1ccc)
and [configurable CUDA delay](https://github.com/qemu/qemu/commit/05b81ced3d0819d9438ea8b80eb81d3cdf3f9336).
Mark Cave-Ayland's [DBDMA register handling](https://github.com/qemu/qemu/commit/6c163811500834f8fa810e240d105468d464cd07)
also differs. Record the QEMU revision, device properties and actual register used. The QEMU tree
has mixed notices. This is a sample of behavior changes, with no imported code. A Patchwork
qemu-devel search for mac99 since December 18 returned no entries. Other series can omit mac99
from the subject.

## Coverage record

The [repository index](emulator-inventory-2026-12-26.tsv) records the exact default tip, date,
repository license metadata, branch and open PR counts, and review depth for every name.
It retains the 597 previously resolved repositories and four unresolved names and adds 33.
Of 630 reachable projects, 81 received a targeted source, documentation or history check.
The other 549 were screened by metadata. A selected entry can be a short status check.
Every one of the previous 44 pending entries received a disposition across the linked reports,
including the [remaining 35 watchlist checks](EMULATOR-WATCHLIST.md). None is a claim of exhaustive
source coverage. The old decisions remain in force unless a linked finding changes them.

| GitHub sample | Count | Scope |
|---|---:|---|
| Recursive network | 485 | Same nine roots as [25 December](../UPSTREAM-LINEAGE-SYNC.md#ecosystem-inventory-2026-12-25), excluding SheepStation. One addition, apikun/macemu. |
| Network branches | 1,749 | 801 distinct tips. Compared with own and actual parent defaults by SHA. 258 forks had at least one branch ahead of parent. This can include shared changes. |
| Network PRs | 43 open, 105 closed without merge | Includes 11 open drafts and nine closed drafts. |
| All branches | 5,665 | 4,517 distinct tips. Includes unrelated targets in broad projects. |
| All open PRs | 1,897 | 438 drafts. Closed without merge also screened since 18 December UTC, 123 records across all projects. |
| Rechecked PRs | 38 | 29 from the previous report and nine comparisons here. 19 merged, 17 open, two closed without merge. All head repositories resolved in the list. |

GitHub GraphQL pages were followed through all branch and open PR lists. Closed PRs used descending
update time, with full history in the network. The 1,857 distinct unequal default-to-tip pairs
were compared by ancestry. Equal hashes were counted directly. All 38 selected PRs had file lists
checked against their reported counts after deduplicating paths. These counts reflect separate
lookup times. No patch-equivalence claim follows from a title, file list or commit count.
The comparison did not audit every branch diff, every merged PR, every file grant or all third-party
projects outside GitHub. Repository license metadata may miss file-specific grants. Preserve credits,
check actual files and follow the [lineage policy](../UPSTREAM-LINEAGE-SYNC.md) before adapting work.

## Repository list for the next sweep

Use the full TSV above together with the previous report and the following additions.
The independent search sampled the first 50 results sorted by update for each of eight terms
(sheepshaver, mac os 9 emulator, powerpc mac emulator, mac99, macemu, classic macintosh emulator,
classic Mac toolbox and macos 32-bit apple silicon), plus related sources and PR heads.
A sheep-shearing game with a matching name was excluded. The four unresolved names remain
emendelson/macemu, Link4Electronics/macemu, Lockl00p/macemu-WiiU and mabam/macemu.

```text
adespoton/utmconfigs
amcchord/M5Tab-Macintosh
andrewnakas/macemu
apikun/macemu
autc04/executor
clang-retro/mac-sdk
codingncaffeine/OpenMac
darlinghq/darling
emreugur35/macos9rpi
fay59/classix
fuzziqersoftware/resource_dasm
G-Nug85/poweremu-qemu
hughbe/MacTypes
JacksonDam/32Silicon
KurdtNervanna/MacPortKit
linuxkid473/ppc-osx-vgpu
lyons88/SawtoothPPC
Marcm2003/platinum
miron302/PowerBridge
nfzerox/VirtualIntelMacOnAppleSilicon
NovaShang/webulator
pappadf/powerpc-sail
retrochristian5000/MacEMUs
rithulkamesh/dcompile
rlucencic/esp32mac
Shagulka/mac32
sp00nznet/macrecomp
Spartan0285/poweremu-qemu
statico/classic-mac
touchHLE/touchHLE
vakesz/mac32
Zertrox123/x64-mac-recomp
zxcv859500/macemu
```
