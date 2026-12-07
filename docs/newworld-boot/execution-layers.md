# The execution layers & contexts (a conceptual map)

> **Status:** 🟡 Active · **Updated:** 2026-08-22
> **Why this doc exists:** Conceptual map of the NewSheep execution layers and contexts during the NewWorld boot.
> _Markers: ✅ done · 🟡 in progress · ⏸ blocked/deferred · ☐ todo._
>
> **Frontier note (2026-07-11):** this is the durable conceptual map (the layer stack + the
> forge-vs-live / arena-vs-static axes) — it is not tied to any one wall. For orientation: the current
> frontier is **[#201](https://github.com/khawkins98/NewSheep/issues/201)**, the accl / MemMgr park `0x50035fd0` in the **CFM bootstrap** (boot-ladder rung 3);
> the older CHECKLOAD / `$ABE9`-[#101](https://github.com/khawkins98/NewSheep/issues/101) walls the diagrams mention are cleared ([#101](https://github.com/khawkins98/NewSheep/issues/101) was a JIT `vperm` bug,
> PR [#200](https://github.com/khawkins98/NewSheep/issues/200)). See [`CFM-BOOT-CLOSURE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CFM-BOOT-CLOSURE.md).

> **Last-updated:** 2026-08-22 · 🌿 iterating · audience: anyone trying to hold the
> NewSheep boot model in their head. This page is the *mental model*; the blow-by-blow
> mechanism lives in `boot-cycle.md`, `nanokernel.md`, and the `FINDINGS-*.md` set.
>
> **Selector note (2026-07-27):** NewWorld defaults to HEAVY, whose arena is host-backed
> through the executable named-entry alias and now reaches Finder. `NS_M18_HEAVY_68K=0`
> selects the historical LIGHT contingency unless legacy `NS_M18_LIGHT_68K=0`
> force-selects HEAVY. The two-axes model (§1-2, §4) still holds.

The single hardest thing about this boot is **not** the stack of execution layers — it is
that **almost every kernel structure exists in two copies**, and most "walls" are just a
pointer aimed at the *wrong copy*. Hold these two ideas and the rest follows:

1. **The layers** — who runs whom (host → NanoKernel → blue → 68k emulator → Mac OS).
2. **The two "which copy?" axes** — *forge vs live* and *arena vs static-ROM*.

---

## 1. The execution layers (who runs whom)

For the current VM-on guest-data probe boundary, use the owning
[data-access lane map](../../SheepShaver/docs/DIAGNOSTICS.md#guest-data-access-observation-lanes).
Host interpreter/JIT selection, guest DR state and NATMEM_EMU backing are distinct;
this conceptual stack does not establish a probe's coverage fraction.

```mermaid
flowchart TD
    H["<b>Host</b>: macOS arm64 + SheepShaver<br/>the PPC→ARM64 JIT / interpreter"]
    NK["<b>NanoKernel</b> (Guest PowerPC, supervisor)<br/>MMU · exceptions · scheduler · permanently resident"]
    BLUE["<b>blue</b> — the NanoKernel's first task<br/>(the 'System task' context)"]
    EMU["<b>68LC040 emulator</b> — Guest PowerPC code<br/>(Apple's, run AS a task)<br/><i>TWO engines, see below</i>"]
    INT["<b>Interpreter</b> — Gary Davidian<br/>65,536-entry opcode dispatch table<br/>executes from ROM"]
    REC["<b>Dynamic recompiler</b> — Eric Traut et al.<br/>emits translated 68k into a<br/><b>RAM code cache</b>"]
    M68["<b>Mac OS 9</b> — Guest 68k code<br/>System · Toolbox · Finder"]

    H -->|"translates &amp; runs PPC"| NK
    NK -->|"creates &amp; schedules"| BLUE
    BLUE -->|"launches"| EMU
    EMU --> INT
    EMU --> REC
    INT -->|"interprets 68k"| M68
    REC -->|"when armed, emits translated 68k"| M68
```

**The insight most people miss:** the 68k emulator is *itself just PowerPC code* that the
NanoKernel runs as a task. So "get 68k running" really means "get the NanoKernel to hand
control to that PPC emulator with the right context." It is a **PowerPC** problem, not a
68k one — the 68k world only appears once the PPC emulator is happily executing.

### 1a. "The DR" is two engines, not one

The ROM ships **two** 68k engines, and each is signed by its author in the decoded image:

| static | signature | what it is |
|---|---|---|
| `0x5036ea00` | `680x0 Emulation written by Gary Davidian` | **interpreter** — flat direct-mapped dispatch table at `0x50380000`, `slot = base + opcode16 * 8`, each slot an 8-byte (work, branch-to-continuation) pair |
| `0x503782a8` | `Dynamic Recompilation by Eric Traut, tuned by Bob Abeles, hacked by Murph` | **dynamic recompiler** — emits translated 68k into a RAM code cache from a ROM template pool |

The ROM contains both engines, but static presence does not establish runtime selection. A fresh
`heavy-finder` calibration for [#1088](https://github.com/khawkins98/NewSheep/issues/1088) reached Finder with the interpreter live and the recompiler
not armed. No positive recompiler-activation fixture exists in the current evidence. M13 did not
provide one: its `0x17fa4738` was the interpreter table slot
`0x17f80000 + 0x48e7 * 8`, not generated code. Do not generalize static capability into a
universal cold/hot policy. Two consequences still matter if a future run proves activation:

- **Translated 68k does not execute from a fixed ROM address.** When armed, it runs as generated
  PowerPC in a RAM code cache. **Do not hardcode that cache's address.** M13's `0x17fa4738` and
  `0x17ffeb20` are interpreter-slot-shaped addresses, while later low-RAM profile clusters at
  `0x10000000`, `0x10300000`, and `0x10600000` were also not cache evidence. Low RAM contains
  unrelated Mac OS PPC, and [#1088](https://github.com/khawkins98/NewSheep/issues/1088)'s calibrated run never armed the recompiler. Raw EDP allocator
  geometry (`base=[EDP+0xb08]`, `frontier=[EDP+0xb20]`, `hard_end=[EDP+0xb0c]`) is calibration
  evidence, not ownership. Only a sealed producer-authenticated relation, revalidated through the
  event, could establish that a bounded block is current emitted output; the [#1088](https://github.com/khawkins98/NewSheep/issues/1088) observer does
  not mint such a relation. A later classifier would also have to match the complete emitted pair.
  So there is **no fixed guest address to hook** for translated 68k work — the wall
  [#1086](https://github.com/khawkins98/NewSheep/issues/1086) hit for call/return joins.
  Nuance worth keeping: the *first* execution of a translated transfer does pass through a
  fixed-ROM lazy call-site linker (`0x503778a0`-`0x503778dc`), which rewrites the call site and
  publishes it with `dcbst/sync/icbi/sync/isync`. A hook there sees sparse **linking events, not
  an extent and not steady-state execution**.
- **Our JIT sees generated code when it exists.** Those translated blocks are guest PowerPC, so
  the host JIT compiles them like any other code. An execution-time hook may match the emitted
  instruction pair only after a separate sealed producer-authenticated relation establishes and
  revalidates bounded current ownership; the current observer cannot do that. Pattern, address,
  or a raw allocator tuple alone is not authority.

The missing guest activation fixture is also exact: at `FE05`, D0/PPC `r8` must equal `0x12`,
`(BE32(active EDP + 0x7a0) & 3)` must equal `3`, A0/PPC `r16` bit 0 must be set, and CR1.SO must
rise from 0 to 1 before `[EDP+0xa14]`. The dormant host path that writes the whole word `3` to the
activation cell is separate and does not prove that guest transition occurred.

When Apple selects the recompiler, that path is **double translation** — 68k → PowerPC by
Apple's engine, then PowerPC → ARM64 by ours. [#1088](https://github.com/khawkins98/NewSheep/issues/1088) did not observe that path in its calibrated
run, so no current performance claim follows.

Detail and the measured evidence:
[`2026-08-22-1086-two-68k-engines.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-22-1086-two-68k-engines.md).
The failed classifier calibration and next falsifiable experiment are banked in
[`2026-08-22-1088-cache-classifier-calibration.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-22-1088-cache-classifier-calibration.md).

---

## 2. The two "which copy?" axes (why the walls keep rhyming)

### Axis A — Forge vs Live

To bootstrap before the real MMU exists, SheepShaver pre-builds **forged** kernel
structures so early code has something valid to read. Once the real NanoKernel programs
its MMU, it uses the **live** structures it derives from `SDR1`. Same cells, two homes:

| Structure | Forge (bootstrap) | Live (real NK) |
|---|---|---|
| KDP (Kernel Data Page) | `0x68ffe000` | `0x1fdfe000` (= HTAB − 0x2000) |
| EDP (Emulator Data) | `0x68fff000` | `0x1fdff000` |
| ContextBlock (blue) | — | `0x1fdff100` |

Reading the **forge** copy while running in the **live** world (or vice-versa) is *the*
recurring trap. It bit `XLM_KERNEL_DATA`, the ECB republish, and most recently the SCC
console base `[KDP-0x900]` (forge got `0xF3012000`; live reads `0`) and the trap vector
`[KDP+0x37c]`. The **three gates** (`NS_M18_TRAMPOLINE` + `NS_M18_NK_SUPERVISOR` +
`NS_M18_PAGED_MMU`) are what put us on the *live* path at all.

### Axis B — Arena vs Static-ROM

The NanoKernel **relocates** its code — including the 68k emulator — into an **arena** at
`0x68000000`, mapped *only* through a BAT register to physical `0x00f00000`. The very same
code also still sits at its original **static-ROM** address (`0x5036xxxx`), which maps
straight to the host's ROM image.

```mermaid
flowchart LR
    subgraph host["Host-backed (JIT can execute directly)"]
        STAT["<b>Static ROM</b> 0x5036xxxx<br/>→ ROMBaseHost<br/>patched by patch_68k_emul()"]
    end
    subgraph arena["DBAT-selected arena (host alias installed)"]
        AREN["<b>Arena</b> 0x680xxxxx<br/>→ DBAT → phys 0x00f00000<br/>executable named-entry alias"]
    end
    JITdirect["JIT direct addressing<br/>(NATMEM_OFFSET | va)"] -->|"works"| STAT
    JITdirect -->|"works through arena alias"| AREN
    note["Translation between the copies:<br/>arena − 0x17d00000 = static<br/>(0x6806e8b0 → 0x5036e8b0)"]
```

**Historical asymmetry, now closed:** direct addressing originally executed the static
copy but faulted on the DBAT-only arena copy. The executable named-entry alias now backs
the arena window selected by the guest, so the faithful HEAVY path executes directly.

---

## 3. The boot journey — and where the HEAVY/LIGHT fork sits

```mermaid
flowchart TD
    A["SheepShaver JIT runs the ROM"] --> B["BootX pre-stage"]
    B --> C["<b>Trampoline</b> (producer) runs under OpenFirmware<br/>builds device tree · relocates the NanoKernel into the arena"]
    C --> D["NanoKernel body runs<br/>programs the live MMU (SR/BAT/SDR1) → live KDP context exists"]
    D --> E["NK creates <b>blue</b>, goes to launch the 68k world<br/>blue's exception-return reads its ContextBlock:<br/>FaultSrcPC / FaultSrcR3 / FaultSrcR4"]
    E --> F{"Where does the launch point?"}
    F -->|"<b>HEAVY/LLE</b> (NewWorld default)"| G["arena emulator 0x6806e8b0<br/>✅ host-backed through executable alias;<br/>runs the real 68k through Finder"]
    F -->|"<b>LIGHT/HLE</b> (NS_M18_HEAVY_68K=0 contingency)"| H["redirect → static-ROM emulator 0x5036e8b0 (host-backed)<br/>+ set XLM_KERNEL_DATA[0x2804] := live KDP<br/>historical forged-context dead-end"]
    H --> I["68k emulator executes into the relocated ROM boot code"]
    I --> J["✅ <b>CLEARED</b>: [live_kdp+0x648] redirect (writer 0x503107fc, reader lwz r10,0x648<br/>@0x503113fc) redirected the scheduler-bctr launch arena->static (0x6806e8c0->0x5036e8c0);<br/>PROGRAM#1 trap gone; r24 now 0x5000002a -- harness-verified"]
    J --> K["✅ <b>HEAVY arena path SHIPPED</b> (PR #9): arena host-backed + executable;<br/>real 68LC040 emulator runs through StartInit -> RAM cfg -> MemMgr -> device/Toolbox init<br/>(dr68k=1, MMIO live). A-line/CompBootStack boot-stack wall cleared (f8846ec6)."]
    K --> M["⛔ <b>CURRENT WALL (2026-06-20)</b>: first service EMUL_OP (0xfe73 CHECKLOAD)<br/>F-line-trapped by the real arena emulator -> SysError 10 -> bra.b * HALT 0x500047ae"]
    M --> L["NEXT: Option-A EmulOp-bridge -- intercept the arena F-line RAISE (PPC site<br/>that sets gpr(24)=[0x2c]), dispatch EmulOp, advance past the op.<br/>DR block-entry hook eliminated; recon the raise-site first"]
```

**Reading the fork:** HEAVY is the NewWorld default and runs the faithful arena emulator
through the executable arena alias. LIGHT is the explicit contingency; it reuses
SheepShaver's static-ROM emulator but leaves the surrounding live NanoKernel state aimed
at the arena, which is why its forged-context approach dead-ended.

---

## 4. Why every recent wall is "the same shape"

Once you see the two axes, the wall sequence reads as one recurring problem — *a pointer
still aimed at the wrong copy* — resolved cell by cell:

| Wall | Wrong copy / missing piece (axis) | Resolution |
|---|---|---|
| Emulator never launches (dr68k=0) | live CB clobbered by the forge republish (A) | preserve InitEmulator's live CB |
| Historical arena-launch SIGSEGV | arena emulator was not host-backed (B) | first LIGHT redirect; ultimately closed by the HEAVY executable arena alias |
| Static prologue faults `ea=0x48000040` | `XLM_KERNEL_DATA` stale/forge (A) | set `[0x2804]` := live KDP |
| PROGRAM#1 trap mis-dispatches (entry=0) + r24=0 | scheduler-bctr launch resume-PC `[KDP+0x648]` points into un-relocated arena vector (B) | redirect `[live_kdp+0x648]` arena->static (0x6806e8c0->0x5036e8c0) -- **CLEARED** via [KDP+0x648] hook |
| **Current**: bctr-launch all-zero PPC context | r3/EmulatorData + sp not delivered to the bctr launch path (A: wrong EmulatorData seed for this launch variant) | deliver r3=LA_EmulatorData + valid sp to bctr launch, OR route through emulator entry 0x5036e8b0 (START68K W1) |

The strategic implication (see `FINDINGS-nk-debugger-poll-wall.md` and the program plan):
the long-term fix is **not** another per-cell patch but **one coherent arena/live context
resolver** — the "producer-fidelity as a single root" idea — with the trap-dispatch fix as
its first real client.

---

## 5. Classic SheepShaver vs NewSheep (and the full-LLE reference points)

It helps to see *what changed*. Classic SheepShaver already runs a nanokernel and the 68k
emulator — but in a **forged, V=P (no paged MMU), HLE** world that a Mac OS ≤ 9.0.4
nanokernel tolerates. The 9.2 NewWorld nanokernel does **not** tolerate it: it demands the
real producer-built environment and a real paged MMU. **NewSheep is the bridge into that
world** — while deliberately keeping a *thin HLE runtime* (the LIGHT path) so we don't pay
for full-system emulation.

### Classic SheepShaver (Mac OS 7.5 – 9.0.4)

```mermaid
flowchart TD
    H["<b>Host JIT</b> (PPC→ARM64) · <b>V=P direct addressing — NO paged MMU</b>"]
    KD["SheepShaver <b>FORGES</b> the environment:<br/>kernel_data (KDP @0x68ffe000) · emulator data · ROM patches"]
    NK["ROM nanokernel (interrupt/dispatch routine)<br/>driven by SheepShaver's <b>ppc_interrupt()</b> thunk"]
    EMU["68LC040 emulator (static ROM, host-backed)"]
    OS["Mac OS 7.5–9.0.4"]
    HW["Hardware / drivers → <b>HLE-replaced</b> via EMUL_OP thunks"]
    H --> KD --> NK --> EMU --> OS
    OS -.->|"Toolbox / driver traps"| HW
    HW -.-> OS
```
Everything lives in the **forge + static + V=P** corner of the two axes. There is no real
Trampoline, no real paged MMU, no live-KDP context — so the "which copy?" problem never
arises. Fast and simple, but it tops out where the OS starts needing the real environment.

### NewSheep (our fork — targeting Mac OS 9.2 NewWorld)

```mermaid
flowchart TD
    H["<b>Host JIT</b> (PPC→ARM64) + <b>REAL paged MMU</b> (live SR/BAT/SDR1) — S1"]
    TR["<b>REAL Trampoline</b> (producer) under a real OF client interface<br/>→ device tree → relocates the real NanoKernel into the arena"]
    NK["<b>REAL NanoKernel</b>: live-KDP context · real scheduler · multitasking<br/>creates <b>blue</b> (System task)"]
    FORK{"blue launches the 68k world"}
    LIGHT["<b>LIGHT</b> (NS_M18_HEAVY_68K=0 contingency):<br/>reuse the host-backed static-ROM emulator"]
    HEAVY["<b>HEAVY</b> (NewWorld default): the real arena emulator<br/>through the executable arena alias"]
    OS["Mac OS 9.2 (NewWorld) — the goal"]
    H --> TR --> NK --> FORK
    FORK --> HEAVY
    FORK -.->|"NS_M18_HEAVY_68K=0"| LIGHT
    LIGHT --> OS
    HEAVY -.-> OS
```
NewSheep adds the whole **real left column** (Trampoline + real NanoKernel + paged MMU +
live-KDP context) — which is where the *forge↔live* and *arena↔static* bridges live, and
therefore where the historical walls sat. The **HEAVY** default now runs the faithful
arena copy; LIGHT remains only as an explicit A/B contingency.

### The full-LLE reference points (real HW / QEMU mac99 / DingusPPC)

These three are "largely the same" — **full low-level emulation**: real firmware, real
nanokernel, real paged MMU, real device models, no HLE shortcuts. They are our *behavioral
oracles* (what a correct boot does), not our architecture.

| | **Classic SheepShaver** | **NewSheep** (this fork) | **Real PPC Mac / QEMU mac99 / DingusPPC** |
|---|---|---|---|
| Approach | HLE (forged environment) | **Hybrid**: real NK/MMU boot + thin-HLE runtime | Full LLE (real everything) |
| Trampoline (producer) | not run (bypassed) | **run (real)** | run on real firmware |
| NanoKernel | ROM NK on **forged** kernel_data | **real NK** booted by the real producer | real NK |
| MMU | **V=P**, no paged MMU | **real paged MMU** (SR/BAT/SDR1) | real MMU |
| Kernel data (KDP) | forged `@0x68ffe000` | **live `@0x1fdfe000`** (from SDR1) | real |
| 68k emulator | static-ROM, under JIT | same (LIGHT) / arena (HEAVY); ROM contains an interpreter and optional dynamic recompiler (§1a); [#1088](https://github.com/khawkins98/NewSheep/issues/1088)'s calibrated run used only the interpreter and no positive recompiler-activation fixture exists | runs inside the guest |
| Hardware / drivers | HLE via EMUL_OP | real device models (machine layer) + some HLE | full device emulation |
| Target OS | 7.5 – **9.0.4** | **9.2** (NewWorld) | any (incl. 9.2.x) |
| Runtime speed | fast (JIT, V=P) | fast runtime + heavier *boot* | slower (full-system) |
| Complexity | moderate | high (it owns the bridge) | very high (device fidelity) |

**The one-line takeaway:** classic SheepShaver = HLE everything in the forge/static world;
full LLE (QEMU/DingusPPC/real HW) = real everything; **NewSheep = real boot + MMU (so the
9.2 NK is happy) with a thin-HLE runtime (so it stays fast)** — and the cost of straddling
the two is exactly the forge↔live / arena↔static bridging the walls keep landing on.

---

### See also
- `boot-cycle.md` — the step-by-step boot sequence (the mechanism behind the journey above)
- `nanokernel.md` — how blue launches the 68k world
- `memory-map.md` — the arena ↔ static-ROM address map and the forge/live KDP duality
- `../archive/2026-06/newsheep/FINDINGS-light-vs-heavy-68k.md` — the HEAVY/LIGHT switch (archived; verdict now in `../HANDOFF.md`)
- `../archive/2026-06/newsheep/FINDINGS-nk-debugger-poll-wall.md` — the LIGHT-path wall (archived; superseded)
