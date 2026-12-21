# Glossary & sources

**Updated 2026-12-18** · [NewWorld boot references](README.md) · [Glossary for newcomers](../GLOSSARY.md)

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

## Sources we leaned on (and what each gave us)

### The code we inherited

Christian Bauer, Marc Hellwig and the [macemu contributors](https://github.com/cebix/macemu)
gave us SheepShaver. Gwenolé Beauchesne's Kheperix provided the PowerPC CPU core.
The [community fork](https://github.com/kanjitalk755/macemu) and Rui Carmo's
[macemu-jit](https://github.com/rcarmo/macemu-jit) carried that work forward, including
the early Linux ARM64 JIT. See the [lineage](../UPSTREAM-LINEAGE-SYNC.md#lineage)
and [copyright notices](../../COPYRIGHT) for attribution.

For [Seamless Mode](../../SheepShaver/src/seamless_regions.cpp), we adapted Isaac Braud's
[SheepRazor](https://github.com/ibraud/SheepRazor) algorithm for turning QuickDraw regions
into a mask of visible windows and menus. SheepStation translates each memory read so the
mask still works when Mac OS maps those regions across noncontiguous pages.

The optional Hosted OpenGL Preview is also Isaac Braud's work. We ported the
[renderer](../../SheepShaver/src/opengl_spike/opengl/gl_context.cpp) and guest library from
SheepRazor 0.2.2. SheepStation copies textures and other inputs
[page by page](../../SheepShaver/src/opengl_spike/guest_buffers.h), so games can use it with
Virtual Memory on. The [port notes](../dev/SHEEPRAZOR-OPENGL-SPIKE.md#renderer-provenance)
list the files.

[`COPYRIGHT`](../../COPYRIGHT) lists everyone whose code we copied or adapted. This page
explains what some of that work does and credits ideas and tests.

### Fixes from the wider macemu family

| What you might notice | Where the fix came from |
|---|---|
| QuickTime and Audion recognize MP3s in Shared Folders. | We ported [Mihai Parparita’s fix](https://github.com/mihaip/macemu) to assign the [Mac file type](../../shared/MacOSX/extfs_macosx.cpp) `MPEG` to `.mp3` files. |
| A classic app sees a very large file as locked. | [Photosounder](https://github.com/Photosounder/macemu) and [Alexei Svitkine](https://github.com/asvitkine/macemu) supplied the size calculation for [shared files](../../shared/extfs.cpp). We added read-only access for oversized forks so an app seeing a shorter length cannot truncate the original. |
| A timer wakes when its deadline changes. | [invariablyafk](https://github.com/invariablyafk/macemu) and kanjitalk755 addressed missed wake-ups in the [macOS timer](../../shared/timer.cpp). Alexei Svitkine’s work helped us clean up the timer thread on shutdown. |
| Interrupt updates on Apple silicon use a lock. | We ported the [ARM64 lock](../../SheepShaver/src/Unix/sysdeps.h) from [e-z-g](https://github.com/e-z-g/macemu). [Cronocide](https://github.com/Cronocide/macemu) addressed the same problem in assembly. |

### What we learned from other emulators

These projects helped us decide what to implement and how to check it. SheepStation's
implementations of the behaviours below are independent.

| Project | Where its influence shows |
|---|---|
| [QEMU](https://www.qemu.org/) with OpenBIOS | Booting the same disk on QEMU's mac99 machine gives us a working sequence of events to compare. Firmware and MacIO addresses differ, so the [boot comparison](BOOTSTATE-DIVERGENCE-PLAYBOOK.md) follows what the guest does. |
| [DingusPPC](https://github.com/dingusdev/dingusppc) | Its VIA/Cuda model helped explain how enabled interrupt flags keep an interrupt asserted. See our [Cuda tests](../../SheepShaver/src/machine/test_dev_cuda.cpp) and [event scheduler](../../SheepShaver/src/machine/event_sched.cpp). |
| [PearPC](https://pearpc.sourceforge.net/about.html) and DingusPPC | Their disk readers provided cross-checks for the [Apple partition map](../../SheepShaver/src/machine/disk_partmap.cpp) and [ATA device](../../SheepShaver/src/machine/dev_ata.cpp). |
| [Dolphin](https://github.com/dolphin-emu/dolphin) | Its PowerPC work informed our [memory mapping experiments](../../SheepShaver/src/machine/test_arena_alias.cpp) and [ARM64 immediate encoding](../../SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-logical-imm.hpp). |
| [dadanobel's Ptolemy](https://github.com/dadanobel/ptolemy) | We tried its Epicycle CPU core (`0ee08b84`) on experimental branches. Epicycle runs translated code inside a Hypervisor.framework VM. [Measuring our own engine during that experiment](../planning/EPICYCLE-DECISION.md) showed where we could reduce the work between translated blocks. SheepStation ships its own JIT. |

### Looking beyond startup

- **Input.** carbjo’s PocketShaver suggested accumulating fractional trackpad scrolls.
  Isaac Braud’s SheepRazor informed the way we [map gamepad controls](../../shared/SDL/video_sdl3.cpp).
  [nerdistmonk’s serial work](https://github.com/nerdistmonk/basilisk68k) pointed to the correct
  [parity settings](../../shared/Unix/serial_unix.cpp).
- **Networking and files.** Benjamin Herrenschmidt's work in
  [Snow](https://github.com/twvd/snow) suggested how to keep
  [long shared-folder names distinct](../../shared/extfs.cpp) and how to
  [follow DNS changes](../../shared/slirp/slirp.c) when the host switches networks.
- **Arithmetic.** SheepRazor and [ShapeShiftShaver](https://github.com/alollini/ShapeShiftShaver)
  helped us check that [AltiVec rounding](../../SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp)
  stays independent of the scalar rounding mode.
- **Timing.** Ptolemy's approach to [CPU pacing](../../SheepShaver/src/include/cpu_pace.h)
  showed how to slow an old game without slowing the guest clock.
- **Graphics.** Sierra Burkhart's [PocketShaver](https://github.com/carbjo/PocketShaver)
  work suggested QuickDraw rectangle-copy tests. [OpenPowerMac](https://github.com/codingncaffeine/OpenPowerMac)
  and [ClassicMac](https://github.com/amcchord/ClassicMac) suggested cases for testing transparency
  and fog in our [Rage 128 renderer](../../SheepShaver/src/MacOSX/ati_pm4_metal.mm).
- **Sound.** We ported the [microphone driver](../../shared/audio.cpp) from
  [macemu-cat7](https://github.com/cat7/macemu-cat7). SheepStation leaves it off until the user
  enables microphone access. Bill Cavalieri’s [sheepforce](https://github.com/billcavalieri/macemu/tree/sheepforce)
  showed how to [limit queued audio](../../shared/SDL/audio_sdl3.cpp) and clear it on pause or stop.

Ken's [Mac OS 9 is having a renaissance](https://www.allaboutken.com/posts/20261211-digesting-sheeprazor-mac-os-9-emulation/)
surveys the wider community, including people building new applications for classic Macs.

### How other projects shaped our tests

The [December experiments](https://github.com/khawkins98/SheepStation/pull/44) used
Mac OS 9.2.2 and separate test tools. Three projects helped us decide what to check.

- **Can two names point to the same file by mistake?** seishun’s
  [macemu patch](https://github.com/mihaip/macemu/pull/1) and the
  [Infinite Mac discussion](https://github.com/mihaip/infinite-mac/pull/179#issuecomment-2780231443)
  prompted a host test with MacJapanese selected. The shared folder cache treated
  ア and ヂ as the same key. [SheepStation #142](https://github.com/khawkins98/SheepStation/pull/142)
  fixed the lookup and a separate case where the 31-byte limit split a character.
- **Which app did Finder open?** Mathieu Tozer’s [Beige Link protocol](https://github.com/mathieutozer/classic-sdk/blob/96da8abfb813b0a7795904da242f70b2dea5b753/Link/PROTOCOL.md)
  handles a file’s data and resource forks separately. Two apps built with
  [Retro68](https://github.com/autc04/Retro68) can have identical data forks and different
  version markers in their resources. The shared-folder test checked both forks inside
  the guest against the host copy after launching the app.
- **How long was the mouse button down?** [Pit’s AppleBridge experiment with Illustrator 8](https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/)
  suggested measuring the time between mouse-down and mouse-up events inside Mac OS.
  Our test app counted guest ticks for clicks and drags before and after installing Direct Pointer.
- **Did the printer receive the document?** [Granny Smith’s LaserWriter notes](https://github.com/pappadf/granny-smith/blob/e1570d4804613fc8acea85ff3747095f884cdd5c/docs/reference/protocols/laserwriter-session.md)
  distinguish printer discovery from the print session. An external prototype on an isolated
  AppleTalk network accepted two SimpleText jobs via Printer Access Protocol (PAP).
  Ghostscript converted each job to a PDF. The [RC2 desktop printer](../../SheepStation/README.md#guest-tools)
  uses Line Printer Remote (LPR). The experiment leaves discovery over default NAT unverified.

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
