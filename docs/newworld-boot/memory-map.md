# Memory map — the Kernel Data Page (KDP), vectors, and what's fixed vs dynamic

> **Index:** [ADDRESS-CODEX.md](ADDRESS-CODEX.md) is the entry-point index that fronts this document.

**Purpose:** the addresses the NanoKernel boot actually turns on — where they live, what they hold,
and (the part that bit us repeatedly) **which are fixed seeds vs NK-computed at runtime.**
**Status:** 🌿 iterating · **Last-updated:** 2026-07-11
**Full detail:** [`../planning/sheepshaver-research/KDP-FIELD-MAP.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/sheepshaver-research/KDP-FIELD-MAP.md)
(exhaustive offset table) · [`../planning/newsheep/reference-study/producer-contract/KDP-CONTEXT-MODEL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-07/planning/newsheep/reference-study/producer-contract/KDP-CONTEXT-MODEL.md)
(the SDR1/KDP model, proven from Elliot Nunn's NanoKernel source).

> **Frontier note (2026-07-11):** the KDP/dispatch walls this page grew up around (`dr68k=0`, the
> EmulOp F-line bridge, the `0x68067ed4`/[#101](https://github.com/khawkins98/NewSheep/issues/101) park) are all **cleared** — [#101](https://github.com/khawkins98/NewSheep/issues/101) was a JIT `vperm` bug
> (PR [#200](https://github.com/khawkins98/NewSheep/issues/200)). The current frontier is **[#201](https://github.com/khawkins98/NewSheep/issues/201)** (accl / MemMgr park `0x50035fd0`, boot-ladder rung 3, CFM
> bootstrap; see [`CFM-BOOT-CLOSURE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CFM-BOOT-CLOSURE.md)). The addresses/fixed-vs-dynamic tables
> below remain the durable KDP reference; inline "current wall" mentions dated 2026-06 are historical.

---

## The two KDP bases — the forge-vs-live duality (the session's recurring root)

The NanoKernel keeps **one** Kernel Data Page, addressed via the single global `SPRG0`, at `HTAB − 0x2000`.
In our hybrid there are **two** in play, and most of the boot bugs were a cell read at the wrong one:

| Base | Address | Origin | Fixed / Dynamic |
|---|---|---|---|
| **Forge KDP** | `0x68ffe000` (`KERNEL_DATA_BASE`) | our paravirtual/trampoline seed, planted *before* the NK programs SDR1 | **FIXED** `[NK-RE: cpu_emulation.h:43]` |
| **Live KDP** | `(SDR1 & 0xFFFF0000) − 0x2000` ≈ `0x1fdfe000` | what the **real NK** self-programs (`Init.s` `mtspr sdr1` once, then `SPRG0 = HTAB−0x2000`) | **DYNAMIC** `[EXT-DOC: elliotnunn Init.s:122-125]` |

> **The disease, in one line:** cold-init builds state on the **forge** KDP; the NK then flips SDR1 so the
> running world reads the **live** KDP; anything not republished to live is read as 0. `[NK-RE]` Recurs on
> seam after seam (EXT/DEC/ECB resolvers, the ECB-republish, the dispatch-context fields). See
> [`KDP-CONTEXT-MODEL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-07/planning/newsheep/reference-study/producer-contract/KDP-CONTEXT-MODEL.md).

Also fixed: `DR_CACHE_BASE = 0x69000000` (forge HTAB) `[NK-RE: cpu_emulation.h:40]`.
Host base: `NATMEM_OFFSET = 0x400000000000` (guest→host: host = `NATMEM_OFFSET | guest`).

---

## The 68k-emulator arena vs the static ROM copy — the launch redirect (2026-06-18)

The 68k launch can target one of two copies of the emulator. They differ in **memory backing**, which is
why the LIGHT path exists. `[NK-RE]` see
[`../planning/newsheep/FINDINGS-light-vs-heavy-68k.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep/FINDINGS-light-vs-heavy-68k.md).

| Copy | Address | Backing | JIT-executable? |
|---|---|---|---|
| **Arena (relocated)** | `0x68xxxxxx` (entry `0x6806e8b0`) | DBAT → phys `0x00f00000`, with the executable named-entry host alias | yes — the default HEAVY path runs it through Finder |
| **Static ROM (patched)** | `0x5036xxxx` (entry `0x5036e8b0`) → `ROMBaseHost` | **host-backed**, `patch_68k_emul()`-patched | yes — JIT runs it with no paged-MMU work |

**LIGHT redirect (historical contingency, `NS_M18_HEAVY_68K=0`):** rewrite blue's CB launch fields by translating arena→static via
`va − 0x17d00000` (e.g. `0x68080000 → 0x50380000`, `0x6806e8b0 → 0x5036e8b0`); `FaultSrcR3` stays
`0x68fff000` (forge EDP, host-backed *data*). The static emulator prologue (`0x5036f900`) reads
`XLM_KERNEL_DATA` at **low-mem `0x2804`** as the Kernel Data Pointer, so the LIGHT path also sets
`[0x2804] := live KDP` (else the prologue faults on the stale `0x48000028`).

> **PRIMARY vs MIRROR (a recurring trap).** The mirror constants `LA_EmulatorCode/LA_DispatchTable =
> `ROMBase+0x460000`/`+0x480000` are **beyond the 4 MB (`0x400000`) ROM image** — they are arena relocation
> *targets* (DBAT-only), **not** host-backed static ROM. The **patched static** region is `0x360000`/
> `0x380000` (→ `0x5036xxxx`/`0x5038xxxx`). Only the static region is a valid host-backed JIT redirect target.

---

## KDP layout — the cells the boot turns on

Offsets are KDP-relative; **negative = the sub-KDP region** below the base. `[NK-RE]` from this session's
disasm + `KDP-FIELD-MAP` unless tagged otherwise.

### Vectors (the `VecBaseSystem[48]` table at +0x360) — DYNAMIC (NK self-publishes to live)
| Offset | Cell | Notes |
|---|---|---|
| +0x374 | EXT (external interrupt) vector → `ExtIntHandlerTNT` (`0x00f14880`) | the EXT/NKHWInfo consumer; reads via global SPRG0 |
| +0x37c | PROGRAM vector | slot/trap dispatch |
| +0x384 | DECREMENTER vector → DEC handler (`0x00f13200`) | the timer tick that drives the scheduler |
| +0x390 | SC (system call) vector → `0x50314ac0` | `[from PRIOR-ATTEMPTS-LEARNINGS, archived]`; not yet independently corroborated against a live disasm at this offset |

### Context model — DYNAMIC (built by NK init, read by the scheduler)
| Offset | Cell | Fixed/Dyn |
|---|---|---|
| +0x654 / +0x658 / +0x65c | `SysContextPtrLogical` / `SysContextPtr` / `ContextPtr` (the currently-running ContextBlock) | DYN |
| +0x660 | `Flags` — `bGlobalFlagSystem` = bit `0x00800000` (set ⇔ 68k System context running) | DYN |
| +0x648 | **scheduler-bctr launch resume-PC** = `LA_EmulatorCode + VectorOffset` (writer `0x503107fc`; reader `lwz r10,0x648(r1)` at `0x503113fc`). In the LIGHT path, redirected arena->static (`0x6806e8c0 -> 0x5036e8c0`) by a hook at NK CB-init seam `0x503109ec`. `[NK-RE]` disasm-verified 2026-06-18. | DYN (NK-computed at init) |
| +0x64c | claimed "loaded NanoKernel base address" = `0x00f10000` `[from PRIOR-ATTEMPTS-LEARNINGS, archived]`. **FLAG — not resolved**: this is the cell immediately adjacent to `+0x648` above, which is documented here with a different meaning (scheduler-bctr resume-PC). Possible off-by-4 mislabel rather than a genuine second cell; not independently corroborated, not measured live. Treat as unverified until disassembled. | UNCONFIRMED |
| +0x5f0 | KCall table / slot-0 yield target | DYN |

### Scheduler — the RDYQ priority run-queue — DYNAMIC
| Offset | Cell | Notes |
|---|---|---|
| −0x970 | ready-bitmask (`cntlzw` → highest ready priority) | idle=bit for prio-3 (`0x10000000`); System=prio-2 (`0x20000000`) |
| −0x9f0 | priority-queue-head array (`'RDYQ'` ASCII tag at −0x9f0+4 = `0x52445951`) | task node = head+8; task = node−8 |
| −8 | the pre-built System (68k/`'blue'`) `'TASK'` descriptor pointer | the task exists at boot, just never readied in three-gate |

### Dispatch / reschedule gate state — DYNAMIC (where the dr68k=0 wall lived, now passed)
| Offset | Cell | Notes |
|---|---|---|
| −0x10 | NK **context-state word** (r7=current-CB[0]) — world-parity `bGlobalFlagSystem 0x00800000`; MSR-shaped low bits | tested by the reschedule body + the 0x700 KCall gate. MEASURED at the S3 MixedMode wall = `0x00a80000` (bit8 SET ⇒ System ctx ⇒ the gate ACCEPTS KCall#1; it is NOT the reject — that's inside handler `0x503143a0`, see PRIOR-ATTEMPTS `+0x5f4`) |
| −0x118 | **resched-pending flag** (byte) | set by `MakeUnready`/the preempt primitive; cleared only inside the reschedule body |
| −0x116 / −0x340 | running-context priority / running-ctx array | the preempt-decision compares ready-prio vs these |
| −0x900 | **SCC (Zilog 8530) console base** (`0xF3012000`) — *NOT* a run-queue | the classic misread; idle `check_work` polls it, `=0` by design |

### Interrupt-fold state (the EXT path) — mixed
| Offset | Cell | Fixed/Dyn |
|---|---|---|
| +0x67c | `EmuIntLevelPtr` → posted 68k IPL | DYN |
| +0x674 / +0x678 / +0x670 | `PostIntMask` / `ClearIntMask` / `TestIntMask` | FIXED (ConfigInfo-seeded init masks) |

### The ECB (Emulator Context Block) — the 68k System task's resume state
- `SysContextPtr (+0x658)` → ECB; ECB is the task's ContextBlock at `task+0x100` (= EDP+0x100, e.g. `0x1fdff100`). `[NK-RE]`
- ECB+0x1fc = `CB+0xfc` = **CB.PC** (the resume PC) = `0x5046f900` (the 68k-emulator entry). DYN.
- ECB+0x1c4 = `CB+0xc4` r24 slot. `[SUSPECTED]`

> **Resolved (2026-06-18) -- PROGRAM#1 trap + r24=0 CLEARED via `[KDP+0x648]` redirect.** The
> 68k first-launch goes through the LIGHT path (CB+0x184/+0x194/+0x19c rewrite ->
> `KCallReturnFromException 0x50313c38`); `[DR68K]` fires. The scheduler-bctr launch uses a
> SEPARATE resume-PC from `[KDP+0x648]` (NOT `CB+0x184`); redirecting it arena->static via a
> hook at `0x503109ec` cleared the PROGRAM#1 trap and resolved `r24` (now `0x5000002a`).
> Treat the older "resume-in-place reads `+0xfc`/`+0x11c`" + the ECB+0x15c theory as
> superseded (ECB+0x15c held the same value by coincidence; two implementations redirecting
> it were falsified). Canonical: [`../planning/newsheep/FINDINGS-nk-debugger-poll-wall.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep/FINDINGS-nk-debugger-poll-wall.md)
> "S2 RESOLVED (corrected)".

---

## NKProcessorInfo record — the PVR slot the boot depends on

The NK's `NKBuiltinInit` cold-init sequence writes the full **PVR** (`mfpvr r12`) into the
`NKProcessorInfo` record (`NKBuiltinInit.s:802-803`):
```
mfpvr r12
stw   r12, KDP.ProcessorInfo + NKProcessorInfo.ProcessorVersionReg(r1)
```
`[NK-RE: elliotnunn/powermac-rom Internal/InfoRecords.a:347-352]`
(`NKProcessorInfoPtr equ $5FFFEFD8`; `NKProcessorInfo.ProcessorVersionReg ds.l 1` at `KDP+0xf20`.)

| Address | Name | Notes |
|---|---|---|
| live KDP `+0xf20` ≈ `0x1fdfef20` | `NKProcessorInfo.ProcessorVersionReg` | full PVR word (`0x000c0000` = G4/7400). This is what `_Gestalt('ppcf')`'s value routine `0x50049546` reads (via `[0x68ffefd8]` → the record). **= 0 on HEAVY** because NK cold-init never ran the `mfpvr` write. |
| forge KDP `+0xf20` = `0x68ffef20` | forge copy of `NKProcessorInfo.ProcessorVersionReg` | paravirtual mirror. Also = 0 on HEAVY. |
| forge KDP `+0xfd8` = `0x68ffefd8` | `NKProcessorInfoPtr` | pointer to the record (= the same record base). `= 0` on HEAVY. |

**Why this matters:** the 68k ROM's MM save-record pool producer (`0x50001180`/`0x500011b2`) tests
`_Gestalt('ppcf')` bit `0x10` at `0x50001192`. If `ProcessorVersionReg = 0` → 'ppcf' returns `0x03`
(bit `0x10` clear) → guard fails → pool is never written into EmulatorData+0xE0 → later MixedMode
Toolbox calls park at `0x680b07f0`. Full dependency chain:
[`FINDINGS-s3a-ppcf-processor-info.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-07/planning/newsheep/FINDINGS-s3a-ppcf-processor-info.md).

**Faithful fix (LANDED — PR [#69](https://github.com/khawkins98/NewSheep/issues/69) Stage-a, 2026-06-26, POKE-LEDGER #26):** the
`[CFGINFO-MIRROR]` block in `sheepshaver_glue.cpp` now writes `PVR_GLOBAL = 0x000c0000` (G4/7400)
into both the live (`0x1fdfef20`) and forge (`0x68ffef20`) copies, mirroring what
`NKBuiltinInit.s:802-803` does. Gated `NS_M18_* && MachineProfileIsNewWorld()`. Result: the
`0x680b07f0` park is eliminated; boot advances to `0x68067ed4` (Stage-b frontier).

---

## Fixed vs dynamic — the one-screen summary

| **FIXED** (seeds / architecture — known up front) | **DYNAMIC** (NK-computed at runtime — must be read live) |
|---|---|
| Forge KDP `0x68ffe000`, DR cache `0x69000000` | Live KDP `(SDR1&~0xFFFF)−0x2000` |
| KDP **offsets** (the layout itself) | Live KDP **base** |
| EmuTrapTable = the KCall surface (emulator code) | The vectors (NK self-publishes to live) |
| Architectural priorities (System task = prio **2**) | ECB contents / saved resume state (CB.PC) |
| Init interrupt masks (Post/Clear/Test, ConfigInfo) | RDYQ ready-bitmask + queue heads |
| ConfigInfo-derived field *layout* | The resched flag / context-state word / running-prio |

**Rule of thumb that would have saved us weeks:** if a cell is *NK-computed*, read it on the **live** KDP
under the real three-gate config and **self-validate the reader** against a known live cell first
(`KDP+0x374 == 0x00f14880`). A "fixed" value read off the forge base is almost always the bug.

---

## Open / unconfirmed
- **(SUPERSEDED) START68K W1 — the scheduler-bctr all-zero PPC context.** This was the 2026-06-18
  LIGHT-path wall. **RESOLVED by the HEAVY arena path (PR [#9](https://github.com/khawkins98/NewSheep/issues/9)):** the real arena 68LC040 emulator is
  launched in its own regime with real `LA_EmulatorData`/stack; `[DR68K]` fires and the 68k runs.
- **Current wall (2026-06-20) = the EmulOp F-line bridge.** The HEAVY 68k reaches device/Toolbox init
  (`dr68k=1`, MMIO live), then F-line-traps the first service EMUL_OP (`0xfe73` CHECKLOAD) → `SysError 10`
  → `bra.b *` HALT `0x500047ae`. Lever = the Option-A EmulOp-bridge (intercept the arena F-line raise).
  Live trace: [`heavy-68k-dr-sequence.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/heavy-68k-dr-sequence.md) + [`../dev/HANDOFF.md`](../dev/HANDOFF.md).
- A clean diagram of the sub-KDP (negative-offset) region layout -- candidate for a mermaid block diagram.
- Cross-check every offset here against `KDP-FIELD-MAP.md` and promote/retag as the unified-model synthesis lands.
