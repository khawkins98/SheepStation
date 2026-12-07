# The NewWorld Boot Cycle — a working reference

> ## ❄ FROZEN RESEARCH ARCHIVE (2026-09)
>
> This tree is a **frozen research corpus**. It records how we got here and what was refuted; it is
> not maintained, and a page here may contradict a newer measurement. Do not extend it, and do not
> treat an undated claim in it as current.
>
> **Still live and kept current** (these four are the exception — trust them):
> [`newworld-boot/addresses.tsv`](addresses.tsv) ·
> [`newworld-boot/BOOT-PAIRING-MATRIX.md`](BOOT-PAIRING-MATRIX.md) ·
> [`newworld-boot/SUPPORTED-ROMS.md`](SUPPORTED-ROMS.md) ·
> [`newworld-boot/I1151-README.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-README.md).
>
> Current state is [`docs/dev/HANDOFF.md`](../dev/HANDOFF.md); how to measure is
> [`docs/dev/HOW-WE-WORK.md`](../dev/HOW-WE-WORK.md).


> **Status:** 🌿 Iterating after first Finder · **Updated:** 2026-08-04
> **Why this doc exists:** Curated working reference for the NewWorld Mac OS 9.x boot cycle and how Operation NewSheep maps onto it.
> _Markers: ✅ done · 🟡 in progress · ⏸ blocked/deferred · ☐ todo._

> **What this is.** A curated, iterable reference for how a NewWorld Power Mac boots Mac OS 9.x —
> the Open Firmware → Trampoline/loader → NanoKernel → 68k-world hand-off — and how SheepShaver's
> arm64 port (Operation NewSheep) maps onto it. Distilled from our own reverse-engineering **and**
> the published sources (Inside Macintosh, IEEE 1275, Elliot Nunn's NanoKernel RE).
>
> It is the **polished artifact**; the raw lab notebook (with supersede banners, dead ends, the
> blow-by-blow) lives in [`../planning/newsheep/reference-study/`](https://github.com/khawkins98/NewSheep/tree/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/reference-study)
> and [`../planning/newsheep/FINDINGS-*.md`](../planning/newsheep/). Pages here *curate* those —
> they don't replace them.
>
> **Audience:** future contributors, and our own future selves — both for getting v1 booting and for
> the v2 pass where we cut back and optimize.

**Machine target.** The HEAVY NewWorld profile presents the coherent machine-visible identity of
`PowerMac3,1` / Core99 (Sawtooth-class): device tree and Name Registry strings, UniversalInfo
machine key `0x3035`, gestalt 400, feature seeds, and the HardwareInit merge path agree. It is a
**PowerMac3,1-compatible hybrid profile**, not a chip-accurate Sawtooth emulator. The deliberate
compatibility exception is `via-cuda` plus its Cuda PowerMgrPlugin path rather than the real
`via-pmu-99` PMU; replacing that device family remains outside [#340](https://github.com/khawkins98/NewSheep/issues/340).

**Status:** the HEAVY path now reaches a settled Mac OS 9.2.1 Finder desktop. The historic wall
descriptions below remain useful mechanism records but are not current status. For the live
post-Finder frontier and next bounded task, always use [`../dev/HANDOFF.md`](../dev/HANDOFF.md); for the
reproducible boot recipe and user-owned media requirement, use
[`HEAVY-BOOT-GUIDE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/HEAVY-BOOT-GUIDE.md).

---

## The boot cycle at a glance

```mermaid
flowchart TD
    OF["Open Firmware (CHRP)<br/>device tree, claim/map, /mmu"] --> TR
    TR["Trampoline / 'Mac OS ROM' loader<br/>(native PEF, runs in the Alternate/'blue' context)"] --> NK0
    NK0["NanoKernel cold-init (Init.s)<br/>SDR1 once → SPRG0 → live KDP (HTAB−0x2000)<br/>build vectors, ECB, ConfigInfo, EmuTrapTable"] --> SCHED
    SCHED["NK scheduler running<br/>RDYQ priority run-queue · DEC tick · idle task"] --> DISP
    DISP{"First dispatch — blue first-launches the 68k world<br/>(KCallReturnFromException; HEAVY default →<br/>real arena emulator 0x6806e8b0)"} -->|"[DR68K] fires"| EMU
    EMU["68k DR emulator + Toolbox<br/>(HEAVY: live ROM/System world;<br/>LIGHT: historical paravirtual devices)"] --> ATA
    ATA["ROM .ATALoad → NativeATAMgr AddBus<br/>APM driver loader → clean-room .ATADisk<br/>DCE + DQE + ATA I/O + AddDrive"] --> VCB
    VCB["File Manager mounts the real HFS<br/>drive 8 / refnum −54 / locked VCB"] --> SYS
    SYS["System 9.2.1 startup<br/>CFM, device init, Process Manager"] --> FINDER["Finder + Desktop<br/>[SYSV] → [BOOT] → [READY]"]
```

*This diagram is the high-level spine; each box is a page below. The media/container and
guest-driver half is detailed in [`BOOT-MEDIA-FORMATS.md`](BOOT-MEDIA-FORMATS.md).*

---

## Pages

| # | Page | Covers | Status |
|---|------|--------|--------|
| ★ | [BOOT-PAIRING-MATRIX.md](BOOT-PAIRING-MATRIX.md) | **Read before writing "X boots" / "X does not boot".** A boot outcome here is a property of a PAIRING (ROM family x guest VM on/off x medium x System x launch path), never of one factor. The standing rule, the checklist, the currently-measured cells with provenance, the worked `[GUEST-DATA-MMU] FATAL` decode, and the profile-inheritance footgun. | 🌿 iterating |
| ★ | [ADDRESS-CODEX.md](ADDRESS-CODEX.md) | **The one index of every "special code"** — guest address/range → name → meaning → deep-doc → env/tool that reads it. The entry point; the pages below hang depth behind it. Tools symbolize against it. | 🌿 iterating |
| ★ | [WHY-DISK-MOUNT.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-07/newworld-boot/WHY-DISK-MOUNT.md) | **The disk-mount MECHANISM (Drive Queue / `_MountVol` / `dev_ata`) — the rung-4 System-load path.** ⚠ Its original "`$ABE9`/`0x68067ed4` park = CFM by-name resolve MISS → [#137](https://github.com/khawkins98/NewSheep/issues/137) S40 registration" conclusion is **SUPERSEDED** (that was [#101](https://github.com/khawkins98/NewSheep/issues/101), closed by the vperm fix PR [#200](https://github.com/khawkins98/NewSheep/issues/200); the frontier moved through [#101](https://github.com/khawkins98/NewSheep/issues/101) to [#201](https://github.com/khawkins98/NewSheep/issues/201), a rung-3 CFM-bootstrap wall — see [`CFM-BOOT-CLOSURE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CFM-BOOT-CLOSURE.md); whether its fix is disk-free or [#194](https://github.com/khawkins98/NewSheep/issues/194)-gated is under active measurement). Read it for the mount mechanism, which is still the correct **rung-4** path, downstream of [#201](https://github.com/khawkins98/NewSheep/issues/201). | ◐ mechanism (conclusion superseded) |
| ★ | [CFM-BOOT-CLOSURE.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CFM-BOOT-CLOSURE.md) | **What the rung-3 CFM bootstrap actually connects** — plain-language: what a code fragment is, what the ~493 boot-closure libraries ARE (the OS's own core shared libraries — InterfaceLib/DriverServicesLib/ATAManager/…, not user software), the pre-mount ~100/781KB vs post-mount ~400 split (and why [#201](https://github.com/khawkins98/NewSheep/issues/201) only needs the disk-free pre-mount portion), the ladder mapping, and the common-confusion clarification that classic Extensions (After Dark/INITs/control panels) are a SEPARATE mechanism at rung 7. **Read to understand what [#201](https://github.com/khawkins98/NewSheep/issues/201) is building.** | 🟢 orientation |
| 0 | [execution-layers.md](execution-layers.md) | **Start here for the mental model** — the execution layers (host → NK → blue → 68k emulator → Mac OS) and the two "which copy?" axes (forge-vs-live, arena-vs-static) that every wall rhymes with; mermaid diagrams | 🌿 iterating |
| 1 | [boot-cycle.md](boot-cycle.md) | The end-to-end sequence, stage by stage (OF → Trampoline → NK → 68k launch → Toolbox); the HEAVY/LIGHT 68k-launch fork | 🌿 iterating |
| 1b | [heavy-68k-dr-sequence.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/heavy-68k-dr-sequence.md) | **★ Live HEAVY 68k DR boot trace + "special codes"** — the two-base address regime (NATMEM vs NATMEM_EMU), arena emulator code map, 68k low-mem vectors, forge KDP/EDP/NKHWInfo, 68k ROM milestones (reset→VBR→Hnfo), current wall. The running map for the active path. | 🌿 iterating |
| 2 | [nanokernel.md](nanokernel.md) | What the NanoKernel is: the two-context model (System/"blue" + Alternate + idle), the RDYQ scheduler, how blue launches the 68k world (HEAVY/LIGHT fork), exceptions/KCalls | 🌿 iterating |
| 3 | [memory-map.md](memory-map.md) | The KDP layout, vectors, the sub-KDP region; **what's fixed vs dynamic**; the forge-vs-live KDP duality; the arena-vs-static emulator copies + LIGHT launch redirect | 🌿 iterating |
| 4 | producer-contract.md *(planned — not yet written)* | What the loader/Trampoline must *produce* for the NK + 68k world (device tree, NKHWInfo, ECB, ConfigInfo) — derive-vs-fixed | ⬜ planned |
| 5 | our-implementation.md *(planned — not yet written)* | How SheepShaver-arm64 maps on: the `NS_M18_*` gates (incl. the HEAVY/LIGHT 68k-launch switch), the seams, the forge config, the thin HLE runtime — and where we diverge | ⬜ planned |
| 5b | [CFM-MIXEDMODE-REFERENCE.md](CFM-MIXEDMODE-REFERENCE.md) | **CFM and Mixed Mode as a lookup reference, not a narrative** — fragment/container layout, TVectors, RoutineDescriptors, and how a 68k caller reaches PPC code and back. Read alongside [`CFM-BOOT-CLOSURE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CFM-BOOT-CLOSURE.md): that page explains *what* the bootstrap connects, this one *how the call actually lands*. | 🌿 iterating |
| 6 | [glossary-and-sources.md](glossary-and-sources.md) | Terms (KDP, ECB, RDYQ, blue task, LIGHT/HEAVY 68k-launch, PRIMARY-vs-MIRROR, Mixed Mode…) + the published sources with what each gave us | 🌿 iterating |
| 7 | [USB-OHCI.md](USB-OHCI.md) | Verified PCI identity, guest-driver path, bounded HID surface, fallback, and limits | ✅ stable |

> **The spine:** the full architecture-first model these pages curate is
> [`../archive/2026-06/newsheep-dr68k/NK-BOOTSTRAP-UNIFIED-MODEL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep-dr68k/NK-BOOTSTRAP-UNIFIED-MODEL.md)
> — the end-to-end model, the divergence map, **the one root the many walls reduce to**, and the
> thinnest-path recommendation.

---

## Conventions (so it stays trustworthy + iterable)

- **Provenance tag every non-trivial claim:**
  `[NK-RE]` = our disassembly/probe (cite addr / `file:line` / SHA) · `[EXT-DOC]` = a published source
  (cite doc + section/URL) · `[SUSPECTED]` = inference, not yet confirmed. Upgrade `[SUSPECTED]`→`[NK-RE]`
  as we prove things; never let a `[SUSPECTED]` ride as fact.
- **Tables for data** (offsets, vectors, fixed-vs-dynamic). **Mermaid for flow/structure** (sequences,
  decision trees, layouts) — text-based so it diffs and iterates; use it where a picture genuinely helps,
  not everywhere.
- **Each page carries a header:** one-line purpose · `Status:` (stub/seeding/iterating/stable) ·
  `Last-updated:` · a short **"Open / unconfirmed"** list at the bottom.
- **Curate, link, don't duplicate:** point to the detailed `reference-study/` doc or the `FINDINGS-*`
  for the full derivation; the wiki page is the distilled, current view.
- **Keep it light.** A good table or a 6-node diagram beats three paragraphs. This is a reference, not a novel.

## How to contribute / iterate
Add or sharpen a claim → tag its provenance → update the page's `Last-updated` + `Open` list → if it
changes the shape, update the relevant diagram. When a `[SUSPECTED]` is confirmed live, upgrade the tag
and cite the run. The lab notebook (`reference-study/`, `FINDINGS-*`) is where raw findings land first;
promote the durable, distilled version here.
