# The boot cycle — stage by stage

> **⚠️ UPDATE 2026-06-19 — HEAVY is now the chosen path and it RUNS the real 68k.** The narrative
> below (LIGHT-default, START68K-W1 wall) is the 2026-06-18 state and is **superseded**. We flipped
> to the **HEAVY / LLE** path (run the real relocated-arena 68LC040 emulator); the LIGHT static-ROM
> redirect was a forging dead-end. The HEAVY 68k DR emulator now starts and executes real 68k ROM
> code (reset → VBR setup → NKHWInfo check → on). The live address map / "special codes" / current
> wall are tracked in **[`heavy-68k-dr-sequence.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/heavy-68k-dr-sequence.md)**.

**Purpose:** the end-to-end NewWorld 9.x boot, and where our three-gate config diverges.
**Status:** 🌿 iterating · **Last-updated:** 2026-07-25

> **Result note (2026-07-25):** HEAVY now completes this cycle through a settled Mac OS 9.2.1
> Finder. The former [#201](https://github.com/khawkins98/NewSheep/issues/201) accl/MemMgr park and other dated “current wall” notes below are
> mechanism history. The storage half now runs ROM `.ATALoad`, guest NativeATAMgr AddBus, a
> source-built `.ATADisk`, real ATA reads, DCE/DQE registration, `_AddDrive`, an HFS VCB,
> System startup, and Finder. See [`BOOT-MEDIA-FORMATS.md`](BOOT-MEDIA-FORMATS.md).
**Full model (depth + citations):** [`../archive/2026-06/newsheep-dr68k/NK-BOOTSTRAP-UNIFIED-MODEL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep-dr68k/NK-BOOTSTRAP-UNIFIED-MODEL.md)
**Launch-path fork (archived — verdict now in [`../dev/HANDOFF.md`](../dev/HANDOFF.md)):** [`FINDINGS-light-vs-heavy-68k.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep/FINDINGS-light-vs-heavy-68k.md)

A NewWorld boot is a **producer → supervisor hand-off.** Open Firmware loads the *Mac OS ROM* file's
**Trampoline** loader; the Trampoline drives OF-CI + HardwareInit and jumps the **NanoKernel**; the NK
programs its own MMU + live KDP and then **launches the 68k System task ("blue")** via the exception-return
path — that launch is the first 68k dispatch (`[DR68K]`). Everything above (Toolbox → Finder) hangs off the
68k world running. NewWorld now defaults to the faithful HEAVY/LLE launch into the executable arena alias
and reaches Finder. `NS_M18_HEAVY_68K=0` retains the historical LIGHT/HLE redirect as an A/B contingency;
legacy `NS_M18_LIGHT_68K=0` force-selects HEAVY.

```mermaid
sequenceDiagram
    participant OF as Open Firmware (CHRP)
    participant TR as Trampoline / loader<br/>(Alternate/"blue" ctx)
    participant NK as NanoKernel
    participant EMU as 68k DR emulator (System ctx)
    OF->>TR: load Mac OS ROM ELF (entry 0x20f078), r5=OF-CI callback
    TR->>TR: self-relocate, slice prcl, OF-CI (/mmu claim/translate), HardwareInit
    TR->>NK: jump NanoKernelEntry 0x50310000
    NK->>NK: install SR/BAT/SDR1 → live KDP 0x1fdfe000 (HTAB−0x2000)
    NK->>NK: build vectors, ECB, ConfigInfo; set up System + Alternate + idle contexts
    Note over TR,NK: blue first-launches the 68k world via KCallReturnFromException<br/>(0x50313c38→0x50313c5c, reading FaultSrcPC/R3/R4 from blue's live CB 0x1fdff100)
    NK-->>EMU: HEAVY (NewWorld default)=real arena emu 0x6806e8b0 /<br/>LIGHT contingency=static-ROM emu 0x5036e8b0
    EMU->>EMU: [DR68K] FIRES; HEAVY continues through Toolbox, storage, System startup, and Finder
```

> **Launch fork (HEAVY vs LIGHT).** When blue first-launches the 68k
> world there are two launch targets (historical mechanism in
> [`FINDINGS-light-vs-heavy-68k.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep/FINDINGS-light-vs-heavy-68k.md)):
> - **HEAVY / LLE** (**NewWorld default**): run the real relocated-arena 68LC040 emulator at
>   `0x6806e8b0`. Its DBAT-selected physical window is backed by the executable arena alias; this is
>   the faithful path that now reaches Finder. Legacy `NS_M18_LIGHT_68K=0` also force-selects it.
> - **LIGHT / HLE** (contingency `NS_M18_HEAVY_68K=0`): redirect the launch to the host-backed,
>   `patch_68k_emul()`-patched **static-ROM** emulator at `0x5036e8b0` (translate `va − 0x17d00000`;
>   `0x68080000→0x50380000`) and reconcile `XLM_KERNEL_DATA` (low-mem `0x2804`) := live KDP. The static
>   emulator (`0x5036xxxx → ROMBaseHost`) is host-backed → the JIT executes it with **no paged-MMU work**;
>   it is the same emulator SheepShaver's host `execute_68k` drives. RESULT: `[DR68K]` fires, no arena
>   SIGSEGV, blue's 68k runs into the relocated ROM boot code.

## Stages (one line each — depth in the model)

| Stage | What happens | Our status `[NK-RE]` |
|---|---|---|
| **0 · OF → Trampoline** | OF loads the ROM ELF; Trampoline relocates, drives OF-CI, jumps the NK | real Trampoline RUNS (`NS_M18_TRAMPOLINE`) |
| **1 · NK MMU install** | NK programs SR/BAT/**SDR1**, builds the live paged-MMU + PTE engine | landed — translates past `0x6806e8c0`, SIGSEGV wall moved |
| **2 · NK init / live KDP** | NK cold-init (in `PPC_DECODE_CACHE`) builds live KDP `0x1fdfe000`, vectors, **and the blue System task** (filed at `[KDP-8]`, prio 2, CB.PC `0x5046f900`) | NK alive + scheduling + builds blue |
| **3 · first dispatch (68k launch)** ✅ | blue first-launches the 68k world (`KCallReturnFromException`); **HEAVY (`NS_M18_HEAVY_68K`)** runs the REAL relocated arena 68LC040 emulator in its own regime | **`[DR68K]` FIRES** — 68k runs real ROM boot code (reset→StartProgram) |
| **4 · Toolbox → storage → Finder** | 68k emulator runs ROM/Toolbox; ROM `.ATALoad` selects the APM ATA driver; NativeATAMgr AddBus brings up the bus; the driver creates DCE/DQE state, serves Prime I/O through ATA Manager, calls `_AddDrive`, and the File Manager mounts the HFS VCB; System/CFM startup reaches Finder | **Complete on HEAVY.** The donor-free [#365](https://github.com/khawkins98/NewSheep/issues/365) disk demonstrates the guest-owned chain with drive 8/refnum −54, a real locked boot VCB, System 9.2.1, and `[READY]`. The historical [#201](https://github.com/khawkins98/NewSheep/issues/201) CFM-closure section below explains a cleared wall, not current state. |

## The launch fork (HEAVY vs LIGHT) and the new wall

The 68k launch reads `FaultSrcPC@+0x184`, `FaultSrcR3@+0x194`, `FaultSrcR4@+0x19c` from blue's live CB at
`0x1fdff100` and exception-returns into the emulator. The two satisfiers diverge only in **where the
emulator code lives**:

| | HEAVY / LLE (**NewWorld default**) | LIGHT / HLE (`NS_M18_HEAVY_68K=0`) |
|---|---|---|
| Launch target | real arena emulator `0x6806e8b0` | host-backed static-ROM emulator `0x5036e8b0` (`va − 0x17d00000`) |
| Memory backing | arena `0x68xxxxxx` via DBAT → phys `0x00f00000`, backed by the executable named-entry alias | `0x5036xxxx → ROMBaseHost` — host-backed |
| Outcome | faithful producer path; reaches Finder | historical A/B path; forged-context dead end |

The LIGHT path is the same emulator SheepShaver's host `execute_68k` drives; it removes paged-MMU JIT
integration from the critical path for *starting* the 68k world. (It also reconciles `XLM_KERNEL_DATA` at
low-mem `0x2804` := live KDP, which the static emulator prologue dereferences as the Kernel Data Pointer.)

**CLEARED (2026-06-18): the PROGRAM#1 trap wall is gone.** The true scheduler-bctr launch
resume-PC cell is **`[live_kdp+0x648]`** (disasm-verified: writer `0x503107fc` computes
`LA_EmulatorCode + VectorOffset = 0x6806e8c0`; reader `lwz r10,0x648(r1)` at `0x503113fc`).
Redirecting it arena->static (`0x6806e8c0 -> 0x5036e8c0`) from a hook at `0x503109ec` cleared
the PROGRAM trap and resolved `r24=0` (`r24` now `0x5000002a`). Truth-harness PASS; `test-jit`=100;
`make e2e` 8.6->Finder PASS.

**Honesty note:** the NK serial-debugger poll did NOT vanish -- it recurs at the static copy
`0x5032751c` (123M decode-trace hits; never exits). The "arena poll gone" claim was an
address-grep artifact. The robust positive signal is: PROGRAM#1 absent + execution reached
`0x50313bf8`.

**(SUPERSEDED) START68K W1 — the bctr-launch all-zero PPC context.** This was the 2026-06-18
LIGHT-path wall (`r3=0`/`sp=0` at the scheduler-bctr → PC=0 → NK debugger poll `0x5032751c`).
**RESOLVED by the HEAVY arena path (PR [#9](https://github.com/khawkins98/NewSheep/issues/9)):** the real relocated arena 68LC040 emulator is
launched in its own address regime, so `LA_EmulatorData` + a valid stack come from the real
producer (not a forged bctr context). `[DR68K]` fires and the 68k runs. (Kept for history;
trail in [`FINDINGS-nk-debugger-poll-wall.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-06/newsheep/FINDINGS-nk-debugger-poll-wall.md).)

**(HISTORICAL 2026-06-20) The EmulOp F-line bridge wall.** _(Cleared — kept for the boot-progression
record. The current frontier is [#201](https://github.com/khawkins98/NewSheep/issues/201) at the CFM bootstrap; see the Frontier note at the top.)_ The
HEAVY 68k runs all the way through StartInit → RAM config → Memory Manager → **device/Toolbox init**
(`dr68k=1`, NanoKernel scheduler healthy, MacIO/SCC/VIA/CUDA MMIO live). It then executed the first
SheepShaver service **EMUL_OP** (`0xfe73` CHECKLOAD) that the real arena emulator couldn't dispatch →
F-line trap → vector 11 → exc-mgr → `SysError 10 (dsLineFErr)` → `bra.b *` HALT @`0x500047ae`. The
EmulOp-bridge (route EMUL_OPs to `EmulOp_Handler`, intercepting the arena emulator's F-line *raise*)
resolved it, and the boot marched on to the [#101](https://github.com/khawkins98/NewSheep/issues/101) park (later cleared) and now [#201](https://github.com/khawkins98/NewSheep/issues/201). Live trace:
[`heavy-68k-dr-sequence.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/heavy-68k-dr-sequence.md) + `docs/dev/HANDOFF.md`.

## Open / unconfirmed
- **EmulOp-bridge interception point:** find the arena emulator's F-line-raise PPC site
  (~`0x6806xxxx`, sets `gpr(24)=[0x2c]`) — the bridge hooks there, dispatches `EmulOp`, advances
  the 68k PC past the op. Recon in flight.
- Cross-link stage 4 (krnl0/CGRP) once the EmulOp cluster is bridged.
