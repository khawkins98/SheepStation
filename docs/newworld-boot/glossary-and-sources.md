# Glossary & sources

**Status:** 🌿 iterating · **Last-updated:** 2026-06-20

## Glossary

| Term | What it is |
|---|---|
| **NanoKernel (NK)** | The tiny PowerPC supervisor inside the "Mac OS ROM" file. Runs the MMU, exceptions, the scheduler, and the 68k emulator; sits between the PowerPC hardware and the mostly-68k "blue task". |
| **Trampoline / loader** | The native (PEF) loader the Mac OS ROM runs under Open Firmware: consumes the OF device tree, sets up the NK, and runs in the **Alternate ("blue")** context. The *producer* of the NK's boot-time inputs. |
| **KDP — Kernel Data Page** | The NK's per-system scratchpad, reached via the global `SPRG0` at `HTAB−0x2000`. Holds vectors, the scheduler run-queue, context pointers, interrupt state. See [memory-map.md](memory-map.md). |
| **Live vs Forge KDP** | *Live* = the KDP the real NK self-programs (`0x1fdfe000`, SDR1-derived). *Forge* = our paravirtual seed (`0x68ffe000`) planted before the NK runs. The gap between them is the session's recurring bug class. |
| **System / "blue" context** | The register context in which the **68k emulator** (Mac OS Toolbox) runs. Its saved state is the **ECB**. Priority 2 on the run-queue. |
| **Alternate context** | The native-PowerPC context inside the blue task — where the **loader/startup** code runs. The loader-synchronous first dispatch happens *from* here. |
| **idle task** | The lowest-priority (3) NK task; what the scheduler runs when nothing else is ready. Three-gate idled here before the 68k-launch landed (2026-06-18). |
| **blue (System task)** | The NK's first/primary task — the System ("blue") context. Its first-launch of the 68k world (via `KCallReturnFromException`, reading `FaultSrcPC/R3/R4` from its live CB at `0x1fdff100`) is the first 68k dispatch (`[DR68K]`). |
| **ECB — Emulator Context Block** | The 68k System task's saved ContextBlock (at `task+0x100`); `CB.PC` = the 68k-emulator entry `0x5046f900`. |
| **RDYQ** | The NK's priority **ready run-queue** (ASCII-tagged `'RDYQ'`). Ready-bitmask at `KDP−0x970`, queue heads at `KDP−0x9f0`. |
| **MakeReady / MakeUnready** | Real NK scheduler primitives (`0x50323ed8` / `0x50323e4c`) that (un)link a task on the RDYQ and (un)set its priority bit. |
| **The 4-gate reschedule chain** | `0x503242a8` — the routine that decides whether to context-switch. **GATE #2** requires the interrupted context's saved `MSR[EE]==0`; our DEC fires at `EE==1`, so a timer can't drive the first switch. |
| **Loader-synchronous dispatch** *(superseded model)* | An earlier model of the first switch into the 68k world (loader reaches its own scheduler site in a translation-on context, passing GATE #2). Measured and refuted; the actual first 68k launch is blue's `KCallReturnFromException` exception-return (see "blue (System task)"). Kept for vocabulary. |
| **Forge "cheat" / seed** | How the bare forge config dispatches: it primes the ECB directly + cold-starts the 68k emulator at reset (`r24=0`), bypassing the reschedule. Our **banked NO-GO** (Stop-rule #6). |
| **`dr68k`** | Our marker for "the 68k DR emulator started" (the `[DR68K] first instruction` log line). `dr68k=0` was the long-standing wall; **passed 2026-06-18** via the LIGHT 68k-launch path. |
| **LIGHT / HLE 68k-launch path** | NewWorld contingency selected with `NS_M18_HEAVY_68K=0` — redirects blue's 68k launch to the host-backed, `patch_68k_emul()`-patched **static-ROM** emulator (`0x5036e8b0`, `va − 0x17d00000`) + sets `XLM_KERNEL_DATA[0x2804] := live KDP`. This historical path first got `[DR68K]` firing but dead-ended on forged launch context. |
| **HEAVY / LLE 68k-launch path** | **NewWorld default** — launches the real relocated-arena emulator (`0x6806e8b0`). The executable arena alias now faithfully backs the NK's DBAT-selected window, so this path reaches Finder. Legacy `NS_M18_LIGHT_68K=0` also force-selects HEAVY. |
| **`NS_M18_LIGHT_68K` / `NS_M18_HEAVY_68K`** | The launch-path switch. NewWorld defaults to HEAVY; `NS_M18_HEAVY_68K=0` selects LIGHT unless legacy `NS_M18_LIGHT_68K=0` force-selects HEAVY. The centralized resolver is NewWorld-only, so the paravirtual boot and opcode harness do not inherit the default. |
| **PRIMARY vs MIRROR (emulator copy)** | The **static/patched** ROM copy (`0x360000`/`0x380000` → `0x5036xxxx`/`0x5038xxxx`, host-backed) vs the **arena/mirror** relocation targets (`ROMBase+0x460000`/`+0x480000`, beyond the 4 MB ROM image, DBAT-only). Only the static copy is a valid host-backed JIT redirect target; conflating the two has caused prior reversals. |
| **Mixed Mode** | Apple's PowerPC↔68k transition mechanism (transition vectors, mode switches) — the runtime boundary above the NK. |
| **Three-gate / LLE config** | `NS_M18_TRAMPOLINE ∧ NS_M18_NK_SUPERVISOR ∧ NS_M18_PAGED_MMU` — the real-NK / live-supervisor / paged-MMU "produce" path (vs the bare forge config). The `NS_M18_LIVE_KDP` + LIGHT 68k-launch work runs inside this context. |

## Sources we leaned on (and what each gave us)

`[EXT-DOC]` — published / external. Per-finding citations live in
[`../planning/newsheep/reference-study/EXTERNAL-DOC-ORACLE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-07/planning/newsheep/reference-study/EXTERNAL-DOC-ORACLE.md);
the short project-level credits are in [`COPYRIGHT`](../../COPYRIGHT) and the root [`README.md`](../../README.md#lineage-and-credits).

| Source | What it gave us |
|---|---|
| **Elliot Nunn's NanoKernel RE** ([elliotnunn/NanoKernel](https://github.com/elliotnunn/NanoKernel), branch `master`@`b2b5613`; + [OldKern](https://github.com/elliotnunn/OldKern) `KDP.h`/`InfoRecords.h`) | The read-as-oracle backbone: the single-SDR1/SPRG0/KDP model, the two-context design, the scheduler/RDYQ, exception/KCall dispatch, the KDP field names. Most "what does the real kernel do here?" answers. **`Init.s` has `InitEmulator`/`Start68k` (the producer→68k hand-off)** — the source-of-truth oracle for the 68k-launch path (the LIGHT/HEAVY redirect was reconciled against it). Structural/behavioral only (branch is machine-named, not 9.0.1-exact) — cite SHA, reconcile vs our live disasm, never copy annotated asm. |
| **[elliotnunn/tbxi](https://github.com/elliotnunn/tbxi)** (`pip install tbxi`) | **Our ROM-dump tool** — `tbxi dump` the 9.0.1 `Mac OS ROM` → `Bootscript`/`MacOS.elf` (the Trampoline)/`Parcels`/`Parcels.src`. The whole static-RE input chain starts here. |
| **[elliotnunn/newworld-rom](https://github.com/elliotnunn/newworld-rom)** | The parcel/`tbxi`/`ndrv`/`gpch` ROM boot model (structural reference). **Repacks from a hardware ROM + binary PEFs — NOT an annotated-source oracle and NOT a no-extract ROM source.** Use for structure, not for InitEmulator source (that's the NanoKernel RE row). |
| **Inside Macintosh: PowerPC System Software** (Apple, 1994) | The 68LC040-emulator dispatch, the Mixed Mode Manager, the emulator context block — the spec for the PowerPC↔68k hand-off (and the reminder it's a mode-switch, not a scheduler dispatch). |
| **Mac OS Runtime Architectures** (Apple) | CFM fragments, transition vectors, the native↔68k boundary, the cooperative "blue task" model. |
| **IEEE Std 1275-1994 (Open Firmware)** | The `/mmu` & `/memory` client-interface method signatures — proved the V=P stub spec-wrong; the OF-CI contract. |
| **Apple BootX source** (APSL) | A worked example of the OF client-interface ABI + flattened device-tree format (shared ABI only — it's the Mac OS X loader, not the Mac-OS-ROM one). |
| **OF Interrupt-Mapping Recommended Practice + Apple TN1062** | `interrupt-map` / `AAPL,interrupts` device-tree semantics. |
| **QEMU mac99 + OpenBIOS** | Behavioral oracle for a *working* boot (caveat: full-system, MacIO at `0x80000000` not our `0xF3000000`; OpenBIOS ≠ Apple OF; behavior not addresses). |
| **DingusPPC** (`viacuda`) | Device-model donor — the VIA/Cuda IFR/IER interrupt crux (`ViaCuda::update_irq`) for the held-level EXT model. Port-vs-oracle in `DONOR-NOTES.md`. (They ban AI contributions *into* their repo; importing their GPL code into ours is fine with citation — never PR upstream.) |
| **Dolphin** (`HW/Memmap.cpp`) | MMU donor — the `UpdateDBATMappings` shadow-arena pattern for S1 paged-MMU (`dolphin_bat_arena.*`). Also the ARM64 codegen idioms (bitmask-immediate encoding). |
| **dadanobel/ptolemy** (Epicycle CPU core, [dadanobel/ptolemy](https://github.com/dadanobel/ptolemy) @ `0ee08b84`) | Hypervisor-backed CPU core evaluated on experimental branches: v1 CPU swap, v2 vendored Tier 3 port, work closed 2026-11-12. The measurements of main made during that evaluation shaped NewSheep's native JIT dispatch thinning. None of its code is on `main` or in any release. Full record in [`docs/planning/EPICYCLE-DECISION.md`](../planning/EPICYCLE-DECISION.md). |
| **68kMLA "Picking apart the NewWorld ROM"** ([thread](https://68kmla.org/bb/threads/picking-apart-the-newworld-rom.4101/)) | Community RE of the parcel/CFM-fragment boot model — `[HEARSAY/secondary]`, cross-checked against tbxi + our disasm. |

## Open / unconfirmed
- Add diagrams cross-referenced from the boot-cycle + nanokernel pages as they land.
- Promote terms here as the unified-model synthesis settles the canonical vocabulary.
