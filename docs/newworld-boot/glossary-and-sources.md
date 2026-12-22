# Glossary & sources

**Updated 2026-12-21** · [NewWorld boot references](README.md) · [Glossary for newcomers](../GLOSSARY.md)

Why does a PowerPC Mac need a 68k emulator? Mac OS 9 and its applications still run code
written for earlier Motorola processors. On Apple silicon, SheepStation translates PowerPC
instructions to ARM64. Some of those PowerPC instructions belong to Apple's own 68k emulator.
That distinction matters when reading a boot log or tracking down a crash in a classic app.

## Glossary

Follow the [execution layers](execution-layers.md) from the universal Mac OS 9.2.2 installer's
[v02.28 ROM](BOOT-PAIRING-MATRIX.md) to the first 68k instruction.

| Term | Role in startup |
|---|---|
| **Open Firmware (OF)** | Supplies the device tree describing the machine. The loader calls the [client interface](OF-CI-FIDELITY.md) for services such as memory allocation. |
| **Trampoline** | The PowerPC loader in the Mac OS ROM. It reads the device tree and prepares the inputs for the NanoKernel. |
| **NanoKernel (NK)** | Apple's PowerPC supervisor. It manages memory translation, exceptions and scheduling. |
| **Kernel Data Page (KDP)** | Holds the kernel's vectors, scheduler state and context pointers. The live address in `SPRG0` depends on the hash table base and RAM layout. Check the [memory map](memory-map.md) before reusing an address from a trace. |
| **Blue task** | The task in which classic Mac OS runs. Its **System** context runs the 68k emulator and its **Alternate** context runs native PowerPC code. See [NanoKernel contexts](nanokernel.md). |
| **RDYQ** | The kernel's ready queue. `MakeReady` and `MakeUnready` change membership and priority bits. The idle task runs when no higher-priority task is ready. |
| **Emulator Context Block (ECB)** | Saved state for the System context. On first launch, the kernel returns through `KCallReturnFromException` using the blue task's saved state. |
| **HEAVY / LIGHT** | The [NewWorld default](../../SheepShaver/src/machine/machine_profile.cpp), HEAVY, runs Apple's relocated emulator in its memory arena. LIGHT (`NS_M18_HEAVY_68K=0`) redirects to the patched static ROM copy for diagnostic comparisons. |
| **`[DR68K]`** | The first-instruction message marks entry into the 68k emulator. Finder and application startup are later milestones. |
| **Mixed Mode** | Apple's mechanism for calls between PowerPC and 68k code within the running system. See [Code Fragment Manager and Mixed Mode](CFM-MIXEDMODE-REFERENCE.md). |

### Reading older traces

June's **three-gate** configuration enabled the Trampoline, NK supervisor and paged MMU
together. **Forge** refers to state supplied by the emulator before the kernel produced its
own. For example, the seed KDP at `0x68ffe000` and the live KDP served different purposes.
**Primary** and **mirror** distinguish the static emulator copy from its relocation targets.
The early **loader-synchronous dispatch** hypothesis attributed first launch to a scheduler
switch. The exception return described above explains why following the four reschedule
gates alone missed that launch. Look up individual sites in the [address codex](ADDRESS-CODEX.md).

## Published sources

[`CREDITS.md`](../../CREDITS.md) thanks the people and projects that helped us. The sources below
are for looking up how Apple's ROM and Open Firmware work.

### Understanding Apple's ROM

Elliot Nunn's tools and research helped us connect names in the documentation to events in a
running Mac. Always check the specific ROM revision before applying an address or layout.

- [NanoKernel](https://github.com/elliotnunn/NanoKernel) (`b2b5613`, especially
  `InitEmulator` and `Start68k` in `Init.s`) and [OldKern](https://github.com/elliotnunn/OldKern)
  (`KDP.h`, `InfoRecords.h`) explain kernel data structures, scheduling and the 68k handoff.
- [tbxi](https://github.com/elliotnunn/tbxi) helped us inspect the boot script, Trampoline
  and parcels in the older 9.0.1 ROM. [newworld-rom](https://github.com/elliotnunn/newworld-rom)
  illustrates how the pieces fit together. The [68kMLA discussion](https://68kmla.org/bb/threads/picking-apart-the-newworld-rom.4101/)
  gave us leads on parcels and code fragments to check against the ROM.

### Published specifications and examples

- Apple's *Inside Macintosh: PowerPC System Software* (1994) and *Mac OS Runtime Architectures*
  describe 68LC040 emulation, Mixed Mode, transition vectors and code fragments.
- IEEE Std 1275-1994 defines the Open Firmware `/mmu` and `/memory` interfaces. Apple's BootX
  source illustrates the calling convention and flattened device tree in the Mac OS X loader.
- The *Open Firmware Interrupt Mapping Recommended Practice* and Apple Technical Note 1062
  explain `interrupt-map` and `AAPL,interrupts` in the device tree.

The [archived research notes](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-07/planning/newsheep/reference-study/EXTERNAL-DOC-ORACLE.md)
(private development archive) preserve individual citations marked `[EXT-DOC]`.
