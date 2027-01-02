# SheepStation architecture

SheepStation is a SheepShaver-derived **Mac OS 9.2.2 runtime for Apple Silicon**, built for thin, fast
emulation, substantial guest execution optimizations and ATI graphics. It has one shared substrate
and two retained profiles.
`paravirtual` keeps the patched-ROM, host-cooperative OldWorld model; `newworld` adds authentic
Trampoline/NanoKernel boot producers, thin MMU reconciliation, and bounded devices.

It is a hybrid, not a full-machine emulator: guest PowerPC and 68k software run while the host
provides selected low-level services. NewWorld adds only what Mac OS 9.2.2 needs; it is not a
cycle-accurate Power Mac.

Mac OS 9.2.2 drives the product defaults and optimization work. Other Classic Mac OS releases are
[softly deprecated, best effort](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy);
their existing execution paths remain available. The shipping 9.2.2 setup uses the media-supplied
v02.28 ROM, Coherent Memory with guest Virtual Memory following the Mac's own Memory setting
([#3451](https://github.com/khawkins98/NewSheep/issues/3451)), and managed Rage128Ps graphics.
The HEAVY/LLE boot path runs authentic guest producers; “HEAVY” names that execution path, not
a full-machine emulation goal. Guest and JIT optimizations reduce work within this bounded
contract; ATI support does not establish universal graphics or game compatibility.

The existing host-backed `.Disk` Prime boundary has an
[exploratory compiled characterization](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/2026-10-04-disk-boundary-spike.md)
for [#2379](https://github.com/khawkins98/NewSheep/issues/2379). It maps a whole-request memory contract that the 2026-10-04 spike judged necessary
for VM-on host-backed I/O; it introduces no new transport or production enablement.
The unused [real-resolver Disk Prime prerequisite](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/2026-10-04-disk-prime-transaction.md)
records admission, lifetime obligations and the remaining S3 binding blocker.

## At a glance

```mermaid
flowchart TB
    APP["SheepStation app (macOS VM manager)"]

    subgraph PROC["SheepShaver process"]
        CPU["CPU execution (PPC interpreter, PPC-to-ARM64 JIT, direct-addressed memory)"]
        SVC["SheepStation Native Services (selective host-native ops; separate seams, no shared dispatcher)"]
        PROFILE{"Machine emulation profile"}
        OW["paravirtual / OldWorld (patched ROM, HLE shims, classic SheepShaver contract)"]
        NW["newworld (Trampoline, NanoKernel, Coherent Memory, OF CI, bounded Core99 devices)"]

        CPU --> PROFILE
        SVC --> PROFILE
        PROFILE --> OW
        PROFILE --> NW
    end

    APP -.-> CPU
    APP -.-> SVC
    OW --> OWOS["Legacy compatibility (softly deprecated, best effort)"]
    NW --> NWOS["Mac OS 9.2.2 (product and optimization target)"]
```

SheepStation manages VM lifecycle; both profiles use the same SheepShaver executable, CPU engine,
direct-addressing model, and Mac-side services. Conceptually, the runtime separates three layers:
**CPU execution** (PowerPC interpreter, PPC-to-ARM64 JIT, and Coherent Memory translation),
**machine emulation** (bounded Core99 hardware devices and Open Firmware), and
**[SheepStation Native Services](#sheepstation-native-services)** (selective host-native
implementations of classic Mac OS operations that keep Mac OS 9 in charge of application state
and fallback).

### Verification highlights

Point-in-time audit results, not live gate output; [TESTING.md](TESTING.md) owns the gates that
run now. The AltiVec figures have no in-repo audit report (the website's
[How it works](https://khawkins98.github.io/SheepStation/architecture.html) page carries the same
summary), so treat them as an unsourced snapshot until one is linked.

- **Coherent Memory:** emulator and guest share one view of every page with ROM `v02.28`, enabling
  guest-controlled Virtual Memory (~11% extra host instructions when VM is active) and in-place
  Restart while retiring BasiliskII and ~6,700 LOC of legacy Routed memory code
  ([details](#system-architecture-coherent-memory-default-and-new-classic-experimental)).
- **Mutation-tested instruction audits:** every instruction suite injects deliberate wrong answers
  to prove the harness catches defects.
  - **AltiVec:** 172 implemented forms mapped (101 ARM NEON, 2 native with pinned fallback, 66
    interpreter, 3 no-op hints); 24,602 comparisons across 10,980 test programs, 21 bugs fixed.
  - **Scalar floating point:** 82 forms across 71,657 comparisons, 24 defects fixed against the
    PowerPC manuals ([details](#scalar-powerpc-floating-point-fidelity)).
  - **Integer:** 1,000/1,000 randomized integer, CR, and XER programs verified against Unicorn
    ([validation record](../SheepShaver/jit-test/PPC-DIFFERENTIAL-VALIDATION.md)).

## Design principle: as thin as necessary

The design test, in the maintainer's words (2026-11-12): **as thin an emulation layer as is
necessary for a full and competent machine.** We want SheepStation faster and more reliable, but not by
brute force. When two designs both work, the one that adds less emulation machinery wins.

**Why it suits this project.** SheepShaver (Christian Bauer and Marc Hellwig, first released for
BeOS in 1998, open-sourced in 2002) never emulated Apple's disk, video or network hardware. It
patches the Mac ROM so hardware probing is skipped, installs its own small Mac OS drivers, and has
those drivers execute a reserved opcode (an EmulOp) that traps into host C++, which does the work
with a host file, window or socket (`rom_patches.cpp`, `rsrc_patches.cpp`, `emul_op.cpp`). On the
`paravirtual` path the guest sees a complete Mac while very little of the machine is emulated. The
same idea is now called paravirtualization: IBM's VM used hypercalls (DIAGNOSE) in the 1970s, the
term came from the Denali and Xen work around 2002-03, and virtio made it a shared standard that
QEMU, KVM and Apple's Virtualization framework use. The difference is how the driver gets in.
A virtio guest ships its own driver; Mac OS 9 has none, so we inject ours by patching ROM and
resource bytes at fixed offsets, which must be found again for each ROM. That injection mechanism
is the part that has aged, not the idea. Work that makes it less dependent on fixed offsets keeps
the thin model.

The supported 9.2.2 `newworld` path is less thin. It already emulates the bounded set of devices
9.2.2 needs ([machine layer](#oldworld-and-newworld-paths): ATA/ATAPI and DBDMA, OHCI and USB HID,
display and ATI, interrupt controller and timers). "Thin" also used to mean a thin CPU and memory
model: no real MMU, guest memory mapped directly. That no longer holds for this path either: Mac
OS 9.2.2 on its own ROM runs the real NanoKernel, which needs real address translation, which is
why Coherent Memory (below) is the default. On this path, thin means adding emulated hardware only
where an injected driver cannot serve, adding only the translation the path needs, and removing
what it no longer needs.

**The worked example: Epicycle and QEMU.** In 2026-11 we tried a hypervisor-backed CPU twice
([history and decision](planning/EPICYCLE-DECISION.md)). The version that swapped only the CPU
inside SheepShaver reached the Welcome screen. The version that took on its own firmware, devices
and the raw ROM grew to about 50k lines in five days and stalled at a gray screen. QEMU `mac99`
already does full-machine emulation well, and we use it as our oracle; a second full machine would
rebuild QEMU and give up the one advantage this project has. A measurement of main then showed
why a hypervisor CPU could not win on this workload either: RAM-region JIT code, the part a
hardware MMU could speed up, is 15.7% of the CPU thread to READY against a 30% kill line, and the
C-side software translation bucket about 5.8%; the boot also executes 54.4M system-class
instructions, each an exit if delegated to main's interpreter (8.7M with optimistic batching)
(n=1 boot; [#2927 WP0](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6823494886),
[correction](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6825792536)).
The cost that remained was in main's own dispatch and contracts.

**What is SheepShaver's design and stays:** EmulOps and the 68k F-line bridge, ROM patches,
native ops, `EXEC_RETURN`, HLE Open Firmware, the ROM, and VirtClock. **Not settled:** identity
translation before the guest sets SDR1, and the ROM, SheepMem and device-tree apertures. The
sources disagree: [#2927](https://github.com/khawkins98/NewSheep/issues/2927) lists pre-SDR1 identity and the apertures among WP2's tripwire subjects,
while the [strategic review](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-strategic-review.md) proposes
removing pre-arm identity and keeping the ROM, SheepMem and EmulOp apertures as SheepShaver's
design.

**What is a removal candidate** now that Coherent Memory runs the real NanoKernel. These come from
a source-only census of main's CPU at `fe9c2e584`
([hook census](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-hook-census.md)); none has a measured hit count
yet, and WP2 of [#2927](https://github.com/khawkins98/NewSheep/issues/2927) adds the default-off
counters that will say which actually fire:

| Contract | What it does today | Why it is a candidate |
|---|---|---|
| Forged kernel data (KDP/EDP) and the PC-keyed IRP view | The 68k arena sees the live NanoKernel interrupt block while NanoKernel, ROM and host code see a forged copy; `rfi` and DEC delivery copy fields between them. "Live" is the per-boot NanoKernel identity, not the current SDR1 (see Coherent Memory below) | Routed-era residue; an architectural MMU cannot express a PC-dependent view. Highest value (WP3; [design](planning/2026-11-13-CPU-CONTRACT-UNIFICATION.md)) |
| Host-resolved exception vectors | Kernel exceptions use host-resolved handlers. Foreign supervisors run checked physical vector stubs | Running the real stubs, checked by an in-band shadow and the QEMU exception census (WP4) |
| No interrupt delivery inside the 68k arena | Polls are suppressed in the DR emulator and arena ranges; delivery happens at C dispatches, and since [#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stages 3b and 3c the arena jump-cache probe at each taken `bclr` and even-CTR `bcctr` (the end of a 68k instruction) tests every pending flag and returns to C for it, so the delivery points are the same instruction boundaries | Real hardware interrupts there (QEMU's first DEC arrives from the arena); trial after WP4 |
| Lenient illegal and privilege handling | Unknown opcodes are skipped as no-ops, no privilege checks, unknown SPRs read 0 and drop writes | Count hits first; fail-stop if zero through boot and lifecycle |
| Host-BAT remap under `NATMEM` | `mtspr` BAT remaps host memory so `NATMEM`+EA aliases the BAT's PA | Likely redundant once XLATE serves by PA; still load-bearing for arena fetch, so last |
| Past-RAM read-0 in the JIT only | JIT loads past RAM read 0; the interpreter faults | A consistency fix, either way |

Performance work follows the same test: adopt a JIT technique only when measurement shows it pays
([technique table](planning/EPICYCLE-DECISION.md#what-we-took-from-it),
[dispatch-thinning design](planning/2026-11-12-CPU-DISPATCH-THINNING.md)). No second machine and no
second CPU authority.

## OldWorld and NewWorld paths

| Concern | `paravirtual` / OldWorld | `newworld` |
|---|---|---|
| Boot contract | Classic SheepShaver: ROM patches and HLE shims establish the environment. | The guest's Trampoline and NanoKernel establish the NewWorld environment. |
| Machine underneath | Host-cooperative SheepShaver contract; no MMIO bus or device models by default. | Bounded `PowerMac3,1`-compatible machine layer: MMIO bus, interrupt/timer path, storage, USB, display, ATI, and a minimal Open Firmware Client Interface. |
| Memory model | Direct addressing, without a per-access software MMU walk. | Coherent Memory (`NS_M18_XLATE`): software TLB following guest BATs, segment registers, and HTAB (`NATMEM + PA` hits), coarse arena/low-memory backing, and registered emulator apertures. |
| CPU and Mac services | Shared PPC interpreter/JIT and SheepShaver-derived Mac-side services. | The same shared components. |
| Product boundary | Retained legacy compatibility, softly deprecated and best effort. | Mac OS 9.2.2/v02.28 is the product target; other admitted pairings are best effort. See the [support policy](newworld-boot/BOOT-PAIRING-MATRIX.md#product-boot-support). |

Machine policy is resolved once at startup into an immutable `MachineConfig`, before any
`NewWorldMachine` device is configured (`ConfigureCore`, `ConfigureStorage`, `ConfigureDisplay`,
`ConfigureUSB`, `ConfigureRuntime`, `ConfigureProducers`) or ROM, CPU, or firmware setup runs. The
`NewWorldMachine` C++ object itself is default-constructed earlier, at file scope before `main()`
starts — that constructor only zero-initializes storage and reads no `MachineConfig`/profile state,
so no device is actually built until its `Configure*` calls run inside `main()`, after
`MachineConfigInit()` ([#1261](https://github.com/khawkins98/NewSheep/issues/1261)). It owns the
profile, MMIO selection, graduated NewWorld-default gates, HEAVY/LLE choice, and coherent
display/ATI identity and topology treatments. Read-only diagnostic observers are deliberately not
machine policy and remain outside this snapshot. Existing focused accessors read the snapshot so
downstream code does not reinterpret ambient environment state independently
([#928](https://github.com/khawkins98/NewSheep/issues/928)).

NewWorld's composed core has one owner, `NewWorldMachine`. It stores SCC, VIA, Cuda/ADB, OpenPIC,
ATA, ATAPI, ATA DBDMA, OHCI, USB HID mouse, and native display-control state. Core and storage
topology plus injected services are configured once; cold construction and guest Restart project
that stored contract through the same reset and callback-binding implementations. Restart cannot
quietly substitute a second interrupt, scheduler, or storage topology. USB's measured delayed attachment state
also lives there, while the frontend supplies scheduler ticks, guest-memory access, shared PCI IRQ
routing, cursor feedback, and user-facing diagnostics. The owner also holds primary, slave, shared optical, and
standalone optical backends; runtime optical replacement transfers ownership under the ATA region
lock, while retired media is closed afterward. Both NewWorld product storage topologies provision
the runtime packet model at ATA device 1: native-separate keeps `system.dsk` at device 0, while
legacy-combined keeps its exact combined image and partition boot identity at device 0. Old World
continues through its separate CD-ROM driver. Frontend diagnostics receive explicit read-only
capacity/status values and bounded sector reads rather than aliases to those owning handles. It also owns the MMIO descriptors and registration
of that core/storage/USB/display-control set, split into phases to preserve the established placement
of separately owned ATI regions. The same composition owner stores the native display and USB
periodic timer identities and uses one start/stop path for cold boot, Restart, normal shutdown, and
atexit; the host scheduler and MMIO locking remain injected services. The owned core, display,
storage, USB, and producer set now also expose one ordered Restart reset plus shared cold/Restart
bind/start and shutdown stop boundary, so the frontend cannot omit one device from Restart. ATI and PCI callbacks retain their established
positions inside that order without transferring device ownership. ATI, PCI, their MMIO
registration, and process-wide host teardown remain bounded S2 slices of
[#925](https://github.com/khawkins98/NewSheep/issues/925), so this is not yet the final composition
boundary.

### KeyLargo ATA / ATAPI storage and DBDMA transfer modes

On NewWorld Macs, storage hangs off the KeyLargo IDE controller (`ata-3@20000`, taskfile MMIO at
`0xF3020000`, OpenPIC IRQ `0x0d`) paired with its Apple DBDMA channel (`0xF3008800`, edge-sensed
OpenPIC IRQ `0x0e`). Both fixed hard disks (`dev_ata.cpp`) and optical drives (`dev_atapi.cpp`)
share that controller and DBDMA engine (`dev_dbdma.cpp`), matching real Power Mac G4 hardware:

- **ATAPI optical DMA (`NS_M18_ATAPI_DMA`, default ON):** CD-ROM `PACKET` reads stream directly into
  physical guest RAM through DBDMA scatter-gather descriptors (physical bus addresses supplied by
  Mac OS `PrepareMemoryForIO`, compatible with both VM-off and Coherent VM-on).
- **Fixed-disk Multiword DMA 0–2 (`NS_M18_ATA_DISK_DMA`, default ON; `=0` PIO rollback):** Fixed
  disks advertise MWDMA0–2 in `IDENTIFY DEVICE` (words 49, 53, 63, 64–68), accept `SET FEATURES`
  modes `0x20..0x22`, and execute `READ DMA` (`0xC8`/`0xC9`) and `WRITE DMA` (`0xCA`/`0xCB`)
  moving up to 128 KiB per command across DBDMA scatter-gather chains with a single completion
  interrupt. `dev_dbdma.cpp` decodes Apple DBDMA `reqCount == 0` as 65,536 bytes. To protect HFS+
  volume integrity under VM-on scatter-gather, `WRITE DMA` stages the entire command into a 128 KiB
  buffer and commits atomically via one `file_write_sectors()` call only upon exact full transfer
  completion; any abort, `SRST`, drive-select change, or reset discards uncommitted bytes cleanly.
  Shared-bus routing isolates active ATAPI DMA and fixed-disk DMA strictly by selected device, and
  DBDMA MMIO accesses serialize under `ATA_CORE99_BASE` (`DBDMA -> ATA -> OPENPIC` lock order).
- **Guest partition driver requirement:** Disks initialized by Apple Drive Setup (or
  `sheep media create --preformat-from`) carry Apple's `Apple_Driver_ATA`, which negotiates MWDMA2
  automatically; synthetic disks carrying SheepShaver's `atadisk.s` remain on PIO (`0x20`/`0x30`)
  until `atadisk.s` is taught DMA.
- **Generated ATA drivers** follow the same path for system, fixed secondary and exchange
  disks. The ROM reads a driver from disk before Mac OS starts. Previously that made
  startup depend on which SheepStation build created the image. Today the Unix ATA file
  backend serves the current driver for eligible images on both PIO and DMA reads.
  The ATA controller and guest filesystem continue to handle normal I/O. Apple drivers,
  unknown drivers and ATAPI optical media receive no substitution.

  | Owner | Responsibility |
  | --- | --- |
  | `ata_driver.py` and `apm.py` | Define the current payload, historical hashes, retirement list and disk layout. |
  | `gen_ata_overlay.py` and `dev_ata.cpp` | Build and validate the guest view. Keep the original driver on disk and bind snapshots to the view. |
  | `sheeplib/media.py` and `sheep` | Inspect images, check launch eligibility and perform explicit copy upgrades. The app delegates to these tools. |

  Removing automatic support keeps the digest available for recovery. Removing a layout
  or a snapshot reader requires a separate compatibility decision. See the
  [upgrade path and retirement criteria](../SheepShaver/docs/DEV-ATA.md#driver-lifecycle).
- **Steady-state PIO path:** When PIO is active, multi-sector commands still batch into single host
  `pread`/`pwrite` syscalls (`#3242`), `AtaRead` mid-sector 16/32-bit FIFO hits run as a frameless
  leaf, and thread-local `MMIOAccessPC` tracking on the 16-bit direct path is refcount-gated behind
  armed 16-bit diagnostic consumers.
- **User control:** SheepStation exposes **Mac Settings → Advanced → Storage bus → Disk Transfer
  Mode** (`Automatic`, `DMA — Hard disk & CD-ROM`, `Mixed — CD-ROM DMA, Hard disk PIO`, and
  `PIO — Compatibility`), persisting `disk_transfer_mode` per Mac and scrubbing stale launch
  overlays.

Profile precedence within that resolver is `NS_MACHINE`, the `machine` preference, the deprecated
`NS_NW_TRAMPOLINE` alias, then default `paravirtual` in the low-level resolver. Product launchers
explicitly select `newworld` for 9.2.2; the resolver default is retained compatibility, not the
recommended product setup. The preference deliberately outranks the alias
because the slot launcher presets the alias; reversing them would make an explicit OldWorld profile
start the NewWorld machine layer ([#481](https://github.com/khawkins98/NewSheep/issues/481)).

There are two profiles but one additional diagnostic configuration: `NS_MMIO_BUS=1` enables the
bus and device models under `paravirtual`. Code that needs to know whether devices are live checks
`MachineUsesMMIOBus()`, not only the profile.

The guest-internal stack—host → NanoKernel → `blue` → 68k emulator → Mac OS—is a separate view of
the NewWorld runtime. It is mapped in
[`newworld-boot/execution-layers.md`](newworld-boot/execution-layers.md).

### The ROM's two 68k engines

"68k emulator" in that stack is not one thing. The Mac OS ROM ships two engines for 68k code.
SheepStation runs this code as ordinary guest PowerPC and has no 68k emulator of its own. Outside one
throwaway experiment (below), only the interpreter has been observed running; no recompiled 68k
code has reached a desktop. Neither engine is part of the NanoKernel; the NanoKernel
hands control to them.

| Engine | Identity in the decoded ROM | How it runs 68k code |
|---|---|---|
| Interpreter | `680x0 Emulation written by Gary Davidian`, `0x5036ea00` | Fetches one 68k instruction and branches through a flat table with one 8-byte slot per 16-bit opcode (`0x50380000 + opcode * 8`). |
| Dynamic recompiler | `Dynamic Recompilation by Eric Traut, tuned by Bob Abeles, hacked by Murph`, `0x503782a8` | Translates 68k code into PowerPC in a RAM code cache. Once a call site is linked, control runs cache to cache and does not re-enter ROM. |

The guest executes a relocated copy of this code, the **68k arena**, at
`0x68000000`–`0x68100000` (the interpreter's table is at `0x68080000`). Older names in this
repository blur the two engines: the `jARN` counter covers the whole arena, `jDR` covers the static
ROM window, and `DR_EMULATOR_BASE` (`0x68070000`) sits at the start of the recompiler's code band,
not the interpreter's. "The DR emulator" in comments and log lines does not say which engine.

What is measured, and what is not:

- **The interpreter carries the load on the supported arm (VERIFIED, 2026-11-14, n=3 boots of
  Mac OS 9.2.2 on v02.28 at `30086ca34`).** Of about 278M returns to the C dispatcher before the
  harness's READY marker, about 198M are arena-to-arena taken `bclr`, which is how the
  interpreter's handlers dispatch (inferred, not separately counted), and 90% of those land in the
  interpreter's opcode table. This is why the dispatch-thinning work
  ([`planning/2026-11-12-CPU-DISPATCH-THINNING.md`](planning/2026-11-12-CPU-DISPATCH-THINNING.md))
  targets arena branches: the cost being removed is SheepStation's round trip per 68k instruction, not
  the interpreter itself. Since C4 stage 3b (the arena jump cache, default on) about 190M of those
  arena branches go block to block without the dispatcher, and C dispatches to READY fall to about
  88-92M (n=3, same arm); stage 3c adds the arena `bcctr` dispatch (about 11M more), leaving about
  76-77M (n=3).
- **The recompiler was not armed in the one run that tested for it (VERIFIED, n=1 boot
  configuration with three probe runs, 2026-08-22):** a `heavy-finder` boot of Mac OS 9.2.1 on v02.27 reached the Finder through the
  interpreter
  ([calibration](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-22-1088-cache-classifier-calibration.md)).
- **The recompiler is never armed on the supported arm, and not on the QEMU oracle as booted
  (VERIFIED, 2026-11-14: one main boot, three QEMU boots).** The System asks for it once at boot
  (emulator-control call FE05, selector `0x12`) and the ROM refuses. The ROM accepts only when
  bits 0 and 1 of EmulatorData `+0x7a0` are both set; emulator reset sets bit 0, and only the
  ROM's RunDiags routine sets bit 1, when the cache-size nibble the Trampoline copies from NVRAM
  into NKSystemInfo `+0x129` is non-zero. SheepStation has skipped RunDiags since the 2002 SheepShaver
  import and starts each test boot from fresh NVRAM; QEMU runs RunDiags but supplies a zero byte.
  So every 68k instruction on the supported arm runs in the interpreter. QEMU as it boots is
  interpreter-only too; given one injected byte it arms the recompiler and reaches the Finder
  (n=1), so an oracle for recompiler-on behaviour exists.
- **Arming it is not a switch (throwaway experiments, 2026-11-14).** With the NVRAM byte
  supplied and RunDiags' recompiler block allowed to run, the ROM armed the recompiler on 5 of 5
  boots and every one failed before the desktop. The first cause is a SheepStation defect
  ([#3008](https://github.com/khawkins98/NewSheep/issues/3008)): on `icbi` the decode cache
  drops only blocks that start in the flushed line, so a block the recompiler has just patched
  at its last word keeps running stale. With the decode cache bypassed for the recompiler's
  code range, 2 of 2 armed boots reached READY and shut down cleanly, against 6 of 6 failures
  with it (one same-build pair; the other builds differed in instruments). With the [#3008](https://github.com/khawkins98/NewSheep/issues/3008) fix
  (blocks are dropped when any word overlaps the flushed range), 3 of 3 armed boots passed
  without the bypass (throwaway arming patch, n=3). Ruled out by measurement: stale JIT translations, and the recompiler's stores and
  fetches reaching different memory. Tracked in
  [#3006](https://github.com/khawkins98/NewSheep/issues/3006). Full record:
  [`planning/newsheep/2026-11-14-rom-68k-recompiler-arming.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/2026-11-14-rom-68k-recompiler-arming.md).
- **UNDETERMINED:** whether real hardware ran with it armed (not measured), and
  whether anything arms it during app use after boot (nothing in the ROM sets the bit later).

Two consequences for anyone reading or instrumenting this layer. An address in the arena does not
say which engine owns execution, and every `r24`-based 68k instrument reads the interpreter's
program counter at fixed ROM seams, so it is structurally blind to recompiled code
([why, and the route that does work](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-22-1086-two-68k-engines.md);
[tool-selection rules](../SheepShaver/docs/DIAGNOSTICS.md)). And default behaviour must not depend
on the interpreter returning to the C dispatcher for every 68k instruction. The guest-clock handoff
still needs one C dispatch with `r24` equal to the Ticks producer; [#2995](https://github.com/khawkins98/NewSheep/issues/2995) only stops the jump-cache
probe from hiding it, while direct chains, stage-1 fall-throughs and probe hits (ROM or arena)
after the route bound still bypass it.

### New Classic (experimental, `architecture newclassic`)

A third profile, opt-in ([#2851](https://github.com/khawkins98/NewSheep/issues/2851)). It keeps the retail v02.28 ROM's 68k emulator, Toolbox and
MPLibrary but removes the NanoKernel, Open Firmware/Trampoline and every device model: the
emulator's KCall trap table and `sc` are served on the host by a PseudoKernel
(`machine/pseudo_kernel.cpp`), the same shape as Apple's Classic environment. The host authors the
kernel records the emulator reads (each word receipted `[PK-FORGE]`), builds an 11-node device
tree from the ROM's own Parcelfile, schedules MP tasks as cooperative coroutines with preemption at
host polls, and answers devices by HLE (`.Disk`, Sheep video ndrv, PRAM, Egret/Cuda, a 60 Hz VBL
rail, ADB). The 68k emulator arena runs in the JIT. Guest RAM is V=P at physical 0 and guest VM
is off by design. Behaviour sources and the licensing audit are in the file header. Nothing
measured on this profile is evidence about `newworld`.

## How much SheepShaver remains?

No single percentage says “how much SheepShaver is running.” Source inventory does not measure
runtime ownership, so this answer separates source and profile behavior.

**By source inventory**, compared with direct parent `rcarmo/macemu-jit` and counting only
`SheepShaver/src/`:

| Relationship to upstream | Files |
|---|---:|
| Unchanged upstream files | 194 |
| Modified upstream files | 131 |
| Deleted upstream files | 65 |
| Added by SheepStation | 177 |

Upstream has 390 files in this subtree and SheepStation has 502. The 194 unchanged files are about half
the upstream inventory and 39% of the current tree: an upper-bound source proxy, not execution
coverage. Rewrites concentrate in the CPU loop, Unix entry point, glue, AArch64 JIT, and ROM patcher.
SheepStation adds 95 `src/machine/` files, including 57 offline tests.

**At runtime**, the answer depends on the profile:

- An OldWorld guest follows the classic SheepShaver boot and service architecture. The NewWorld
  machine layer stays inactive by default, but the guest still uses SheepStation's modified CPU loop,
  native ARM64 JIT, host frontend, and other shared code. It is architecturally close to classic
  SheepShaver, not an unchanged copy of another SheepShaver build.
- A NewWorld guest keeps that shared SheepShaver substrate but uses SheepStation's boot, MMU
  reconciliation, firmware interface, and device-model work. It is the more divergent path.

No profile-specific execution coverage is measured; do not present source percentages as executed code.

<details>
<summary>Reproduce the source inventory</summary>

The counts were measured at `f9782e48f` on 2026-08-12. SheepStation and its direct parent no longer
share a Git merge base, so triple-dot comparison fails; compare their trees directly.

```bash
git fetch rcarmo                                    # rcarmo/macemu-jit
NEW=f9782e48f
git ls-tree -r --name-only rcarmo/master -- SheepShaver/src/ | wc -l
git ls-tree -r --name-only "$NEW" -- SheepShaver/src/ | wc -l
git diff --name-status rcarmo/master "$NEW" -- SheepShaver/src/ | cut -f1 | sort | uniq -c

U=$(git ls-tree -r --name-only rcarmo/master -- SheepShaver/src/ | sort)
C=$(git diff --name-only rcarmo/master "$NEW" -- SheepShaver/src/ | sort)
comm -23 <(echo "$U") <(echo "$C") | wc -l

git diff --name-only --diff-filter=A rcarmo/master "$NEW" -- SheepShaver/src/machine/ | wc -l
git diff --name-only --diff-filter=A rcarmo/master "$NEW" -- SheepShaver/src/machine/ \
  | rg '/test_' | wc -l
```

</details>

For ancestry and upstream pickup policy, see
[`UPSTREAM-LINEAGE-SYNC.md`](UPSTREAM-LINEAGE-SYNC.md).

## Shared execution engine

The [PPC hardware-MMU investment proposal](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PPC-HVF-ARCHITECTURE-DECISION.md)
records [#2808](https://github.com/khawkins98/NewSheep/issues/2808)'s bounded feasibility evidence, authorized persistent scalar experiment
and requirements for considering a separate engine. It changes no shipping execution path.
The follow-on attempt to run the guest on a hypervisor-backed CPU (Epicycle) was closed on
2026-11-12; see [its history and decision](planning/EPICYCLE-DECISION.md) and the
[design principle](#design-principle-as-thin-as-necessary) above.

The Apple Silicon backend is a direct, hand-written PPC→ARM64 compiler. It does not use upstream's
dyngen backend, which is disabled on AArch64. `NS_USE_JIT=0` selects the interpreter for diagnostics;
otherwise both machine profiles use the JIT.

The main implementation is
`SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp` (~23.8K lines), with code-cache support
in `jit-target-cache.hpp` and dispatch in `ppc-cpu.cpp`. The standalone ROM harness exercises the
same compiler. Detailed invariants and tests live in [`../SheepShaver/jit-test/README.md`](../SheepShaver/jit-test/README.md).

Under **Coherent Memory** (`NS_M18_XLATE=1`, the sole active NewWorld memory architecture), the main
AArch64 JIT stays active across both guest VM-off and guest VM-on: RAM-PC block-cache entries are
keyed by `(PA, IR)` (`xl_key` in `ppc-jit.cpp`) and `icbi` invalidates across mapped physical-page
aliases (`ns_xlate_icbi_cross_alias`), while non-eager-aperture or unmapped RAM fetches fall back to
the translation-safe decode cache. Historically, the retired Routed Memory VM-on path published a
host Mach-VM shadow (`[NW-VM-SHADOW] INSTALLED`) and switched post-publish PPC code to a separate
**canonical instruction-JIT lane** (`ijit`, `guest_instruction_jit_live.cpp`) that revalidated every
compile against live guest translation state without publishing or chaining its output. Mach-VM shadow
publication was retired in [#3510](https://github.com/khawkins98/NewSheep/pull/3510) (under Coherent
Memory with physical-zero RAM, `PPC_OP_NW_VM_SHADOW_PUBLISH` declines with `[XLATE] VM-SHADOW DECLINED`
and `ns_m18_vm_shadow_publish()` fails closed / prints `[NW-VM-SHADOW] RETIRED`), so production boots
no longer enter `ijit`. That canonical `ijit` lane remains in source for explicit diagnostic opt-in
(`NS_GUEST_INSTRUCTION_A64=1`), alongside four NewWorld-default-ON graduated gates in
[`newworld-boot/GRADUATED-SELECTORS.md`](newworld-boot/GRADUATED-SELECTORS.md) and
`SheepShaver/src/machine/machine_profile.cpp`: `NS_IJIT_CACHE` (whose certification re-walks SR, the
BAT pair, and both PTE words for `ijit`) sits downstream of three MMIO span-ownership predicates
(`NS_GDM_SPAN_ONCE`, `NS_MMIO_SPAN_FAST`, `NS_MMIO_SPAN_HULL`), which remain active on canonical
data and MMIO transactions; paravirtual is unchanged. Measurements and controls:
[`planning/PERF-EVIDENCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md).

The guest runs on one host thread, with synchronized helper threads for I/O. See
[`../SheepShaver/docs/CONCURRENCY-MODEL.md`](../SheepShaver/docs/CONCURRENCY-MODEL.md).

### Scalar PowerPC floating-point fidelity

When a classic Mac application executes a PowerPC floating-point instruction on Apple
Silicon, the guest can observe both the result and the state it leaves behind. The
interpreter and the AArch64 JIT must agree with the guest architecture on both. Native
JIT code handles some forms directly. Others use the interpreter through a
one-instruction bridge. The [scalar FP audit](https://github.com/khawkins98/NewSheep/issues/3129)
records which routes the fixtures exercised for each instruction form.

The audit corrected signed-word conversion ties, single-precision result classification,
fused rounding, and FPSCR state for arithmetic and comparisons. For example, `fctiw`
now rounds 2.5 to 2 in nearest mode. The audit also corrected
single-precision stores, added the 7400's indexed integer-word store, and implemented
the 7400 rule that flushes ordinary rounded subnormal results to signed zero when
FPSCR.NI is set. These changes matter when guest code checks a condition bit, reads
the rounding status, or reloads a value written to memory. See the
[conversion evidence](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I3129-SCALAR-FP-CONVERSIONS.md) and
[per-form inventory](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I3129-SCALAR-FP-INVENTORY.md).

Interpreter and fallback agreement alone can miss a defect in their shared helper.
The fixtures derive expected results from the PowerPC manuals, cross-check selected cases
against QEMU, and verify that the scorer rejects deliberately wrong expectations.
For `frsp`, QEMU's 750 model reports a normal result class for certain subnormal
outputs. SheepStation follows the manual's classification at single precision before
widening the value for the floating-point register. See the
[conversion boundary evidence](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I3129-SCALAR-FP-CONVERSIONS.md#boundary-and-overlap-cohort).

The final audit covered 82 forms, verified merged fixes for 24 linked defects, and
passed 71,657 comparisons across the default and exception-enabled builds, plus 20
undecoded-word checks. Performance was unmeasured. The fixtures cover instruction
semantics and exception state. Physical vector entry, guest handler execution, and
saved-state return are tracked in [WP3](https://github.com/khawkins98/NewSheep/issues/3116)
and [WP4](https://github.com/khawkins98/NewSheep/issues/3117).
See the [final evidence](https://github.com/khawkins98/NewSheep/issues/3129).

Building on that semantic contract, when compiled without `PPC_ENABLE_FPU_EXCEPTIONS` the AArch64
JIT lowers 21 non-record (`Rc==0`) scalar FP forms across opcodes 59 and 63 directly to ARM64 FP
instructions (`NS_JIT_SCALAR_FP=0` rollback) using the host's live `FPCR.RMode` for all four
rounding modes while routing subnormal/Inf/NaN/non-binary32 fused edge cases, `FPSCR[NI]`
subnormal flushing, and `FPSCR[FPRF]` updates through cold trampoline `ns_jit_fp_slow_tramp`
(preserving hoisted `RSHADOW_MSR` in `x12` plus `Q16..Q31`). Alongside scalar FP, the JIT lowers 14
additional AltiVec forms to NEON (including saturating arithmetic, pack, and horizontal-sum ops
preserving sticky `VSCR[SAT]` via `emit_vscr_set_sat_if_v3_nonzero()`), caches up to 8 AltiVec VRs
intra-block in `V24..V31` (`NS_JIT_VR_RA=0`), and routes RAM-target `bcctr` indirect branches
through the keyed RAM jump cache (`NS_JIT_JUMP_CACHE_RAM_BCCTR=0`). Reported PowerPC G4 clock speed
defaults to **900 MHz** (matching late 9.2.2 Power Mac G4s and QEMU `mac99`, avoiding QuickTime's
100 MHz quality-degradation heuristic) while holding the 100 MHz bus clock and 25 MHz timebase
fixed (`cpuclock` pref / **Mac Settings → Advanced → Processor**, 100–2000 MHz).

## The thin MMU layer — running NewWorld over direct addressing

SheepShaver maps a guest address to host memory with a fixed offset instead of walking guest page
tables on every access. This direct-addressing model is central to the JIT's speed and simplicity.
NewWorld complicates it because the guest NanoKernel programs real BAT and page-table state and
expects code and data at those translated addresses.

SheepStation keeps the `NATMEM + PA` direct backing for translated RAM hits and reconciles guest
address translation through **Coherent Memory** (`NS_M18_XLATE`):

1. **Software TLB and guest-map translation (`NS_M18_XLATE`)** follows the guest's BATs, segment
   registers, `FlatPageList`, and hashed page table across interpreter, legacy JIT, `ijit`, and
   DR=1 host HLE handlers, serving hits at `NATMEM + PA` and leaving emulator-invented regions
   (ROM, KDP/EDP, device-tree top-up, SheepMem) on registered host apertures.
2. **Coarse direct-view backing (`NATMEM_EMU` and `S1-LOWMEM`)** gives host/68k views direct
   backing without inventing successful guest state: `NATMEM_EMU` mirrors `[0, 0x69000000)`
   (covering the `0x68000000`–`0x68100000` 68k-emulator arena) plus the `0xFFC00000`–`0xFFFFFFFF`
   ROM high shadow, and `S1-LOWMEM` replaces the old `0x3000` window to map `[0x00000000, 0x00c00000)`
   (`+0x4000` across `[0, 0x00bfc000)` once the NanoKernel page list verifies, with the
   `[0x00bfc000, 0x00c00000)` tail resolved for host reads via `ns_xlate_host_tail`).

Earlier **Routed Memory** (now retired, `#2871` Phase C) served memory flat and bridged bootstrap vs.
live views with coarse aliases plus targeted coherence copies (`#308` motivated the full software
TLB; historical worked example in
[`newworld-boot/EDP-TICK-ARENA-RELOCATION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/EDP-TICK-ARENA-RELOCATION.md)).

<a id="system-architecture-coherent-memory-default-routed-memory-legacy-new-classic-reserved"></a>

### System architecture: Coherent Memory (default) and New Classic (experimental)

Since [#2871](https://github.com/khawkins98/NewSheep/issues/2871) the NewWorld lane has one named
system-architecture setting -- the `architecture` pref, or `NS_ARCHITECTURE` in the environment
(the env wins) -- chosen once per launch and printed as `[ARCHITECTURE]` before the first guest
instruction. Its values are stable because SheepStation offers them per Mac in Mac Settings →
Advanced → System architecture (manifest field `system_architecture`, written to the `architecture`
pref at launch; legacy saved `"routed"` manifests migrate on read to Coherent Memory per
[#3501](https://github.com/khawkins98/NewSheep/pull/3501); New Classic launches through the
`newclassic-product-v0228` profile on the Mac's own disk (`--system`, read-write) after an APFS
snapshot of it -- `SheepStation/core/src/system_architecture.rs`, `newclassic_snapshot.rs`).

- **Coherent Memory** (`coherent`, the default and sole active NewWorld memory architecture). Every
  guest access -- interpreter, legacy JIT, `ijit`, and host HLE inside a DR=1 handler -- goes
  through one software TLB that follows the guest's own BATs, segment registers and hashed page
  table (`NS_M18_XLATE`; contract in `SheepShaver/src/include/guest_xlate.h`, design in
  [`newworld-boot/I1621-TRANSLATION-DESIGN.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1621-TRANSLATION-DESIGN.md)).
  A hit is served at `NATMEM + PA`; a miss becomes the guest's own DSI/ISI. The legacy JIT keeps
  an inline data-TLB mirror and keys RAM-PC blocks by `(PA, IR)`. Emulator-invented regions
  (ROM, the forge/live KDP/EDP pages, the device-tree top-up, SheepMem) stay apertures on their
  host backing. The emulator and Mac OS therefore agree on where every page is, so nothing has to
  be reconciled by Routed Memory's flat patches.
- **New Classic** (`newclassic`, experimental). The host-reconstructed kernel
  ([#2851](https://github.com/khawkins98/NewSheep/issues/2851); see "New Classic" above). The value
  selects the `newclassic` machine profile in `MachineConfigResolve`, and `pseudo_kernel.cpp`
  provides the `ns_architecture_newclassic_available()` capability hook, so a build without it
  would still refuse with `[ARCHITECTURE] REFUSED`. It prints its own
  `[ARCHITECTURE] architecture=newclassic` receipt from `MachineConfigInit`.
- **Routed Memory** (`routed`, **retired in `#2871` Phase C**). Historically served memory flat and
  reconciled mismatches with coarse aliases, targeted coherence, the NanoKernel-window split
  (`#1882`), DR=1 routes (`#2250`, `#2333`, `#2350`), gap-1/gap-2 device views (`#2403`, `#2513`),
  `NK-RELOC-V2P`, and Mach-VM shadow publication (`[NW-VM-SHADOW]`). Retired across `#3501`,
  `#3506`, `#3509`, and `#3510`: any `NS_ARCHITECTURE=routed` or `architecture routed` setting is
  now refused with `[ARCHITECTURE] REFUSED` and treated as unset (`coherent`), and `ns_m18_vm_shadow_publish()`
  no longer installs a host shadow.

Coherent Memory is the default on exact `v02.28` for **both guest Virtual Memory off (64/128/256/512
MiB) and guest Virtual Memory on (128/256/512 MiB)** ([#2871](https://github.com/khawkins98/NewSheep/issues/2871):
Stages 1-4 [#3367](https://github.com/khawkins98/NewSheep/pull/3367),
[#3369](https://github.com/khawkins98/NewSheep/pull/3369),
[#3372](https://github.com/khawkins98/NewSheep/pull/3372),
[#3374](https://github.com/khawkins98/NewSheep/pull/3374), independent `v02.28` DSI/ISI handler
recipes [#3377](https://github.com/khawkins98/NewSheep/pull/3377), Phase B default-ON promotion
[#3381](https://github.com/khawkins98/NewSheep/pull/3381), SheepStation observer / RAM policy
updates [#3375](https://github.com/khawkins98/NewSheep/pull/3375),
[#3379](https://github.com/khawkins98/NewSheep/pull/3379), and Phase C Routed Memory retirement
[#3501](https://github.com/khawkins98/NewSheep/pull/3501),
[#3506](https://github.com/khawkins98/NewSheep/pull/3506),
[#3509](https://github.com/khawkins98/NewSheep/pull/3509),
[#3510](https://github.com/khawkins98/NewSheep/pull/3510)). Under Coherent VM-on, WP3-K Stage 6
(`edp-one-page`) auto-arms alongside KDP/InfoRecord alias geometry across 128/256/512 MiB and
PA-indexed `icbi`/swap invalidation; 64 MiB and producer-only stay VM off, and non-`v02.28` NewWorld
ROMs (such as `v02.27`) run Coherent Memory with VM off on a best-effort basis (`[best-effort outside exact v02.28]`).
Mechanics and receipts: the `NS_ARCHITECTURE`, `NS_M18_XLATE` and `NS_M18_GUEST_VM_OFF` rows in
[`DIAGNOSTIC-INDEX.md`](../SheepShaver/docs/DIAGNOSTIC-INDEX.md).

**NanoKernel identity vs. the current SDR1** (`SheepShaver/src/include/nk_kdp_identity.h`). The
NanoKernel places its kernel-data page at `(SDR1 & 0xFFFF0000) - 0x2000` when it first installs
SDR1, then finds it through SPRG0; it never re-derives KDP from SDR1. Every kernel-data consumer
(`ns_nk_live_kdp_base`, the KDP/InfoRecord alias, the Stage 6 EDP frame, the canonical ISI/DSI
exception realm) therefore reads a per-boot identity established at that first install, while
translation (PML, TLB/JIT mirrors, decode cache) follows every SDR1 write. A later SDR1 write is
*foreign* when SPRG0 still names the identity KDP (the identity is kept; Virtual PC 6.1 installs its
own HTAB this way), a *relocation* when SPRG0 already names the new derived KDP (the identity moves
and the old relocation fail-stops still apply), and otherwise follows SDR1 exactly as before.
An install in `Init.s` order (SDR1 first, SPRG0 after) is first seen as foreign and promoted
(*relocated-late*) once SPRG0 follows, checked at the next SDR1 write, the canonical ISI/DSI
preflights and DEC delivery; consumers read the old KDP in between (named risk: S4's disk
`krnl 0` was recorded as relocating KDP again). FlatPageList HLE and the WP3 trap/RFI seals act
only in the kernel's own translation context, while host-side reads of the S1a alias tail
`[0x3000, 0x00c00000)` (through `vm.hpp`) and the direct host readers (RPC, ui_introspect,
disk-repair) resolve through the kernel identity's page list when they run on a non-CPU thread or
are those identified readers (CPU-thread accesses with no DR=1 scope keep the live map; host reads
at or above `0x00c00000` still use the live map through `pml_live_consult_ea`); the eager `forge-kdp-edp` aperture, the upper-RAM
fallback and the `fmc` census are not yet scoped to it. Restart clears the identity; snapshot
restore re-establishes it from the published live KDP, letting the restored SPRG0 decide when that
and the restored SDR1 disagree. `NS_NK_KDP_FROM_SDR1=1` restores the old per-read derivation for
A/B. "The kernel writes SDR1 once per boot" rests on one traced run (`v02.28` universal 9.2.2,
256 MiB, VM on, product medium). On that configuration, `19cebf4b` reached Finder from cold
boot, Restart and snapshot restore with zero foreign routes. Other RAM sizes, New Classic,
other ROMs and restoring a snapshot taken inside a foreign context remain unmeasured.
Receipts and limits:
[`DIAGNOSTICS.md`](../SheepShaver/docs/DIAGNOSTICS.md#nanokernel-kdp-identity-nk-kdp).

**Foreign supervisor realm: physical vector entry** (`SheepShaver/src/include/guest_vec_route.h`,
`NS_EXC_GUEST_VECTORS`, default on). Every exception route above enters a handler resolved from
NanoKernel structures. When another supervisor owns the CPU (Virtual PC 6.1: its own SDR1, SPRG0
and SPRG3 vector table), SPRG0 differs from the established kernel identity. The
realm is foreign even if SDR1 has already returned to its kernel value. A matching nonzero
SDR1-derived KDP and SPRG0 still identify a kernel relocation. Classification precedes route
validation. For ISI and DSI only previously refused contexts change. Foreign `sc` enters
physical 0xC00 and the guest stub selects `[SPRG3+0x30]`. ISI, DSI, EXT, program,
FP/AltiVec unavailable and DEC enter the physical vector with the architectural frame only, after
checking that the page holds the measured NanoKernel stub (under Coherent Memory the stubs are
resident in guest physical memory); the guest's stub then indexes its own `[SPRG3+slot]`. No SPRG,
r1/LR or kernel-data write is made for the foreign context, a refused stub is a fail-stop and
never a NanoKernel fallback, and lazy-FP/AltiVec gating cannot be disarmed by a foreign handler.
Stock boots must report `routed=0`. The LE model's
alignment interrupt (0x600) plugs in through `powerpc_cpu::guest_vector_route`. On `ea8e1934`, Virtual PC 6.1
reached the FreeDOS 1.2 prompt under `NS_PPC_LE_MODEL=munge` on the same product profile
with a VPC-equipped disk. See [measurements](../SheepShaver/docs/PPC-LE-MODE.md#guest-measurement).
Receipts and limits:
[`DIAGNOSTIC-INDEX.md`](../SheepShaver/docs/DIAGNOSTIC-INDEX.md).

**Guest Virtual Memory policy** ([#3451](https://github.com/khawkins98/NewSheep/issues/3451),
`SheepShaver/src/include/ns_guest_vm.h`). Whether the guest's StartVM runs as authored is decided
once, in `ns_architecture_finalize()` after PatchROM has bound the ROM identity and `RAMSize`, and
every reader (architecture receipts, the Stage 6 auto-arm, the KDP/InfoRecord alias, the WP4 scope
guards, the StartVM patch) reads that published result. With `NS_M18_GUEST_VM_OFF` unset, the
policy is *guest-controlled* exactly where Coherent VM-on is admitted (NewWorld, exact `v02.28`,
Coherent with XLATE, base-zero 128/256/512 MiB, real Trampoline/NK entry, no legacy EDP redirect
or RAM producer probe): the Mac's saved Memory setting decides, and no saved record means VM on.
Everywhere else it is *hybrid*: StartVM reads the saved setting, but an ON request is declined
through its own `vmOffErr` exit ([#1897](https://github.com/khawkins98/NewSheep/issues/1897)). `=0` forces guest-controlled, any other value forces
hybrid. Because the scoped default arms the Coherent VM-on regime (Stage 6, `rfi_latch=on`, the
KDP/InfoRecord alias) whether or not the guest then starts VM, the Coherent VM-off regime now runs
only out of that scope (64 MiB, non-`v02.28` ROMs, New Classic, OldWorld, or the diagnostic
exclusions above) or under an explicit `NS_M18_GUEST_VM_OFF=1`; timing, A/B and baselined lanes
pin `=1`. Each boot prints `[VM-STATE] policy=... source=...` before the first guest instruction
and `[VM-STATE] state=...` when the StartVM patch runs. The measured cost of VM-on is about +11%
host instructions against VM-off on a matched work-count A/B (measured on Stage 4 before `#3398`'s
`mode=one-page` `rfi-latch` seal).

The thin MMU layer is distinct from the **Machine Layer**. The former reconciles memory and address
translation; the latter supplies devices and interrupts. See
[`planning/MACHINE-LAYER-PLAN.md`](planning/MACHINE-LAYER-PLAN.md).

### NewWorld physical-zero RAM geometry

The NewWorld physical-zero work ([#1148](https://github.com/khawkins98/NewSheep/issues/1148)/[#1151](https://github.com/khawkins98/NewSheep/issues/1151)) established that NewWorld DRAM starts at guest physical
page zero, that `NATMEM_OFFSET=0x400000000000` remains the host direct-addressing base so guest
physical zero never maps to host null, and that the paravirtual OldWorld profile keeps its historical
logical-RAM window at `0x10000000` — treating that realm as NewWorld physical geometry is a known
error. The census is 455 lexical `RAMBase` references across 29 files (447 production across 23).
Detail lives in [the acceptance pair](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09/planning/newsheep/2026-08-29-1151-v1r-alias-acceptance-pair.md).

## Guest time

**Roadmap disposition, 2026-10-14:** the shipping clock remains `clamp`. The optional deterministic
clock/counting/replay programme ([#1997](https://github.com/khawkins98/NewSheep/issues/1997)/[#1950](https://github.com/khawkins98/NewSheep/issues/1950)/[#1951](https://github.com/khawkins98/NewSheep/issues/1951)/[#1953](https://github.com/khawkins98/NewSheep/issues/1953)/[#2000](https://github.com/khawkins98/NewSheep/issues/2000)/[#2001](https://github.com/khawkins98/NewSheep/issues/2001)/[#2002](https://github.com/khawkins98/NewSheep/issues/2002)/[#2004](https://github.com/khawkins98/NewSheep/issues/2004)) is retired
from the active roadmap; existing switches and historical measurements below remain available.
Closure is a scope decision, not proof of deterministic execution, idle savings or new latency
acceptance. [#1990](https://github.com/khawkins98/NewSheep/issues/1990)/[#2085](https://github.com/khawkins98/NewSheep/issues/2085)/[#2066](https://github.com/khawkins98/NewSheep/issues/2066) own bounded QoS/input/VIA work on the supported 9.2.2 setup;
[#2003](https://github.com/khawkins98/NewSheep/issues/2003) owns practical installer progress/deadline contracts without requiring exact guest clocks.

*Architectural decision recorded 2026-09-24 at the maintainer's request and **revised 2026-09-25**
(see Decision). Status claims below are dated 2026-09-24 unless marked 2026-09-25; the epic is
[#1938](https://github.com/khawkins98/NewSheep/issues/1938).*

A real Mac's timebase, decrementer and 60 Hz tick advance with the machine. By default
SheepStation's advance with the **host's** clock. When the host slows the emulator down, the guest
still sees time pass: timeouts expire, ticks land at different instructions, and the outcome
changes.

- **VERIFIED:** SIGSTOP-throttling the emulator reproduces a guest failure: the load stops at
  exactly 64 pages mid-PIO-read, then SysError 113
  ([#1608](https://github.com/khawkins98/NewSheep/issues/1608)). ⚠ 2026-09-25: that stall no longer
  reproduces on current binaries (SIGSTOP 80/20 from the first sel 7: sel 7 reaches 5,214–7,320, and
  the `$FE06` ordinals are identical in 10/10 arms; [step-1 re-score](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5828341719)). Host load changes the VM-on
  outcome ([#1603](https://github.com/khawkins98/NewSheep/issues/1603)). On one binary, the first
  sel 9 arrived 229–461 s after launch at a nearly fixed `$FE06` ordinal
  ([#1883](https://github.com/khawkins98/NewSheep/issues/1883), data point on [#1938](https://github.com/khawkins98/NewSheep/issues/1938)).
- **VERIFIED, a quiet host is not deterministic either:** two pinned VM-off runs on a quiet host
  diverged at CPU record 13, on 60 Hz tick delivery ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) armed-tick matrix, n=1 per arm).
- **Cost:** the load gate (`ns-loadgate.sh`, load5 ≤ 4) blocks most daytime VM-on boots, and
  runs on loaded hosts hid a working VM-on desktop for months.

### One seam, and what sits outside it

`VirtClockInitHost` (`Unix/main_unix.cpp`) injects one `now_ns` source into `g_virt_clock`. By
default it is host `SYSTEM_CLOCK`, read from the commpage since
[#1985](https://github.com/khawkins98/NewSheep/pull/1985), multiplied by `NS_TIME_SCALE`. TB and
DEC (`VirtClockTB`, `VirtClockReadDEC`, the DEC one-shot), VIA counters, the `EventScheduler`
device timers (VBL, USB, ATI vblank, Cuda SR) and `Microseconds` all derive from it. Replacing
that one callback retimes all of them. The RTC and `0x20c` (seeded by `TimerConfigureGuestClock`)
follow it only under `NS_RTC_CLOCK=vm`; see "The calendar clock" below.

Some guest-visible producers are **outside** the seam and have to be paced separately: the host
`tick_func` 60 Hz drive (`0x16a` Ticks, the tick interrupt and `0x3f00`, the synthetic PIC 0x19
tick), the HLE Time Manager, the `guest_clock_trace_sample` windows, and the idle sleeps in
`pownap_wait` and the MMIO poll. Some sources stay on host time by design in every mode: ADB/USB
input, audio drain, display presentation, and other `SetInterruptFlag` callers (audio, ether,
serial). The full inventory is the
[#1938 research comment](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5795873515),
which corrects [#1616](https://github.com/khawkins98/NewSheep/issues/1616)'s table.

**Who writes guest state.** By default the host threads above write guest memory themselves, at
whatever instruction the CPU thread happens to be on. `NS_VIRT_EVENTS=cpu`
([#1999](https://github.com/khawkins98/NewSheep/issues/1999) and
[#2000](https://github.com/khawkins98/NewSheep/issues/2000), default off) changes that. Host
threads queue those writes: `SetInterruptFlag` with its `0x3f00` byte and IRP cells, and
`tick_func`'s `0x16a`, `0x20c` and PIC pieces. The CPU thread applies them in `check_spcflags`,
and it also runs the `EventScheduler` callbacks. With `NS_VIRT_TICK=icount` also set, a timer
fires when the work counter reaches it, so a run's budget is min(tick, DEC, next timer), as in
QEMU. Without it, the pump still picks the moment on host time. In both cases, when a host event
is produced (input, audio, network or serial data) is still decided by host time. Contract and
limits: `SheepShaver/src/include/ns_virt_events.h`.

### Two mechanisms, two questions

| | Load-insensitivity | Determinism |
|---|---|---|
| Question | Does host load change what the guest does? | Do two runs execute the same instruction stream? |
| Switches | `NS_GUEST_CLOCK=clamp` (**the default when unset**, [#1938](https://github.com/khawkins98/NewSheep/issues/1938) design (A); `NS_GUEST_CLOCK=host` opts out); `NS_GUEST_CLOCK=cpu` ([#1987](https://github.com/khawkins98/NewSheep/pull/1987)) and `=work` ([#1994](https://github.com/khawkins98/NewSheep/pull/1994)), opt-in | All default off: `NS_VIRT_TICK=icount` ([#1978](https://github.com/khawkins98/NewSheep/pull/1978)); `NS_VIRT_TB=icount` ([#1991](https://github.com/khawkins98/NewSheep/pull/1991), requires `NS_VIRT_TICK`); `NS_VIRT_CLOCK=icount` ([#1998](https://github.com/khawkins98/NewSheep/issues/1998), requires both) |
| What it replaces | The seam's `now_ns`, plus pacing for `tick_func` and the HLE timer | Tick delivery; TB and DEC; with `NS_VIRT_CLOCK`, the seam's `now_ns` and the HLE timer clock |
| Instrument | `ns-load-ab`, `[GCLK]` receipt | `NS_DETLOG` + `ss-determinism-diff` ([#1945](https://github.com/khawkins98/NewSheep/pull/1945)), pin set in [`TESTING.md`](TESTING.md#run-to-run-determinism-runs-the-input-pin-set-1938-stage-0) |

**`NS_GUEST_CLOCK=cpu`** credits guest time with `min(thread-CPU delta + noted idle, wall delta)`
at checkpoints the host raises at about 1 kHz. A SIGSTOPped or descheduled emulator earns
nothing. It does **not** see contention: on a contended core the CPU thread stays scheduled but
retires less guest work per CPU-second. It also credits JIT compile and E-core time as guest time.

**`NS_GUEST_CLOCK=work`** credits guest time from the guest work actually retired: per-lane units
(a JIT block body entry, a cached-interpreter block, an ijit session, one `do_interpret`
instruction) times a per-lane weight, plus capped nap time. The weights (jit 21.9 ns, cached
53.9 ns, ijit 272 ns, interp 56.2 ns) were NNLS-fitted on quiet `=cpu` boots on one host; the
ijit weight is uncertain by about ±10%. Contention now slows guest time with the guest.

**`NS_GUEST_CLOCK=clamp`** is the default: an unset or empty `NS_GUEST_CLOCK` runs it, and
`NS_GUEST_CLOCK=host` (or `0`, `off`, `false`, `no`) restores the plain host clock. One exception keeps
determinism runs unchanged: when `NS_VIRT_TICK` or `NS_VIRT_TB` is armed and `NS_GUEST_CLOCK`
is unset, the host clock runs, with a `[GCLK] host clock: ...` note (the same "a determinism
switch wins" rule as the RTC default below; `GuestClockResolveMode`, `include/guest_clock.h`).
Clamp keeps guest time on the wall clock but discards whole-process
freezes. A clamp-only heartbeat thread stamps the host clock every 0.5 ms. A stamp gap over 2 ms
records a frozen span, meaning nothing in the process ran (SIGSTOP, or the host descheduled
everything). Each CPU-thread clock observation (a read or a checkpoint) credits its full wall gap.
The exception is the frozen time inside that gap: it is cut to `max_step`, which is 1 ms by default
(`NS_GUEST_CLOCK_MAX_STEP_US`), and never repaid. A gap in which only the CPU thread was busy or
blocked, such as a JIT compile or a `pread`, earns real time. The first build clipped every gap
over 1 ms, and a quiet host lost 12-15% of guest time in its
[acceptance](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5833346041). The design
comes from the [2026-09-25 decision](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5828243539)
and its [sweep](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5830445443). The
only proven load failure, the VM-off SIGSTOP wedge, is the `MacOS.elf` `0x20fea0` Trampoline
bus-clock calibration. It resonates with guest-visible time jumps, not with rate, and the sweep's
model predicts no wedge for steps of 2 ms or less. `[GCLK] mode=clamp` reports `clipped_us`,
`frozen_us`, the busy gaps and heartbeat liveness against the host clock. The clamp is not
determinism, a heartbeat descheduled alone can be misread as a freeze (bounded by the CPU
thread's own gap). Before the default flip it was checked armed against unarmed on `make e2e`,
VM-on smoke, audio and input latency (PR [#2048](https://github.com/khawkins98/NewSheep/issues/2048) and the flip PR).

**`NS_VIRT_TICK=icount` / `NS_VIRT_TB=icount`** follow QEMU's icount rules. A per-lane work
counter owned by the CPU thread (100,000 units per tick, nominal) sets deadlines. The tick and DEC
expiry are delivered on the CPU thread at those deadlines, and `TB = floor(work × TimebaseSpeed ×
1000 / (units_per_tick × 60150))`. Deadlines round up and reads round down. A POW nap warps the
counter to the next deadline. The counter counts blocks, not instructions; exact counting in the
JIT was planned as Stage C ([#1951](https://github.com/khawkins98/NewSheep/issues/1951), now retired). Its first
increment, `NS_ICOUNT_EXACT` (default off, `include/ns_icount.h`), counts executed instructions
per lane beside the work units; JIT blocks are charged at each exit. Nothing is paced on it yet.

**`NS_NAP_TICKLESS`** (default on since 2026-09-26, `=0` opts out; [#2001](https://github.com/khawkins98/NewSheep/issues/2001))
changes only the host side of a POW nap. Instead of polling its wake sources every 1 ms, the nap
waits on a condition variable until its next deadline, bounded by the 25 ms cap or the
virtual-tick ceiling. A `TriggerInterrupt` kick or an `NS_VIRT_EVENTS=cpu` queue wake ends the
wait early; an in-nap timer step can begin another wait. The nap's exits and warp target are
unchanged. Under
`NS_GUEST_CLOCK` the switch is inert: the nap keeps its 1 ms slices, because each slice must be
noted and checkpointed as nap idle for the paced clock to advance.

**Presets ([#2036](https://github.com/khawkins98/NewSheep/issues/2036)).** `NS_TIME_MODE` names the supported configurations, and the emulator expands it at the
top of `main()`. `deterministic` sets `NS_VIRT_TICK/TB/CLOCK=icount`, `NS_VIRT_EVENTS=cpu` and
`NS_RTC_CLOCK=vm`; `host` sets `NS_GUEST_CLOCK=host`; `clamp` changes nothing (it is the default).
A preset fills only unset variables. An explicit switch that contradicts it, or a partial icount
family with no preset, prints `[TIME-MODE] UNSUPPORTED combination`. `ns-load-ab --time-mode`
applies a preset to every arm. Recipes should name a preset rather than the individual switches.

**Composition.** `cpu`, `work` and `clamp` are alternative values of one switch. `NS_VIRT_TICK=icount`
owns tick delivery under either. `NS_VIRT_TB=icount` takes precedence for TB and DEC, which then
never read `now_ns`. With both armed, `=work` switches to a nominal weight (166.251 ns per unit
for every lane and the warp), so TB and the seam advance at one rate. On the tested host that rate
is about 7× wall (smoke, n=1, [#1994](https://github.com/khawkins98/NewSheep/issues/1994)). `NS_TIME_SCALE` multiplies the seam and does not apply to
work-derived TB/DEC. With `NS_VIRT_TB` alone, VIA, the pump timers, `Microseconds`, `0x20c` and
the HLE Time Manager stay on the seam, which is host time unless `NS_GUEST_CLOCK` is set.

**`NS_VIRT_CLOCK=icount`** ([#1998](https://github.com/khawkins98/NewSheep/issues/1998), requires
`NS_VIRT_TICK` and `NS_VIRT_TB`) makes the seam itself `floor(work × 1e12 / (units_per_tick ×
60150))` ns: the same counter, rate and origin 0 as the work TB. VIA, the pump device timers,
`Microseconds`, the `0x20c` value and the HLE Time Manager clock then follow guest work. The
`=work` nominal composition runs at the same rate but is not a function of work alone: other
threads, including the Mach exception thread that can dispatch a VIA read, see its
host-timed checkpoint value, and its origin is host uptime. It refuses `NS_GUEST_CLOCK` and a time
scale above 1. VIA one-shots are also armed at the exact lazy-expiry boundary. What stays
host-timed is the instant the pump or the TM thread runs a due callback, and therefore the
instruction at which that interrupt is taken
([#1997](https://github.com/khawkins98/NewSheep/issues/1997) sub-issues 2 and 3).

**The calendar clock ([#2016](https://github.com/khawkins98/NewSheep/issues/2016)).** A real
Mac's RTC is a separate counter, so a slow CPU does not slow the date. Before [#2016](https://github.com/khawkins98/NewSheep/issues/2016) the RTC
(Cuda `GET_TIME` via `cuda_now_mac` → `TimerDateTime`) and low-mem Time at `0x20c` were the
seed plus seam time, so under `NS_GUEST_CLOCK` they ran 9–62% slow against the wall.
`NS_RTC_CLOCK=host|vm` follows QEMU's `-rtc clock=host|vm`: `host` is the seed plus host
`CLOCK_MONOTONIC` time, and `vm` is the seed plus seam time. The seed is `NS_RTC_EPOCH` or
`time(NULL)` in both modes. The defaults are:

| Armed | RTC default | Why |
|---|---|---|
| nothing, with `NS_GUEST_CLOCK=host` | `vm` | unchanged: the unpaced seam is host time (× `NS_TIME_SCALE`) |
| `NS_GUEST_CLOCK` unset (clamp default), `=cpu`, `=work` or `=clamp` | `host` | the load fix must not slow the date |
| `NS_VIRT_TICK` / `NS_VIRT_TB` (and `NS_VIRT_CLOCK`, which requires `NS_VIRT_TICK`), with or without `NS_GUEST_CLOCK` | `vm` | determinism: the RTC must not bring host timing back |

An explicit `NS_RTC_CLOCK` overrides the default. The contract is in `include/ns_rtc_clock.h`.
Every boot prints `[RTC] clock=… mac=… host_wall=… drift_s=…` at exit.

**The skew this allows.** Under `host` with a paced seam, TB/DEC, `Microseconds`, VIA and Ticks
stay on guest time and only the calendar seconds move to host time. Under load, a guest that
compares RTC seconds with TB or Ticks sees the RTC run fast. The 1 Hz `0x20c` write lands every
60 paced ticks, so under load it can advance by more than one second per write. **SUSPECTED,
not read:** no Mac OS path compares the two. The boot-time calibrations we know of by
reputation are TimeDBRA against a VIA timer and the NanoKernel reading the TB frequency from the
device tree, and both stay on one clock. Nobody has searched the ROM or System code for an
RTC-vs-TB check.

**Status, 2026-09-24:**

- **VERIFIED** ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) arm-1 acceptance, ROM 9.0.1 × VM off × q314, n=3 per cell): `=cpu` passes
  SIGSTOP 50/50 (ticks@READY in the quiet band, and the unarmed near-wedges are gone). It **fails**
  under 12 busy loops (1434–1683 ticks against a band of [889, 1205]): the CPU-time ratio is about
  1.04, but the guest needs 24–29 CPU-seconds against 15–20. Most arms were load-invaded by a
  parallel build, so the quiet band is not clean.
  ⚠ **Qualified 2026-09-25: that "fail" is the ticks@READY band only, not a guest outcome.** Re-scored
  on outcome, CPU contention never changed a VM-off result: busy loops 8/8 READY unarmed and 17/17
  across all arms, `$AF0` 0000, wall-to-READY inside the quiet range. A slower real Mac also takes more
  ticks to boot, so the band scored "guest time equals guest work", not "load changes what the guest
  does". VM-on busy loops were never run (UNMEASURED)
  ([step-1 re-score](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5828341719)).
- **SUSPECTED** (validation only, [#1994](https://github.com/khawkins98/NewSheep/issues/1994), n=2, most arms invaded): `=work` holds the band under
  both stimuli (SIGSTOP 1005/1003, busy loops 1054/996, quiet 994/996), including when the busy
  loops cost 1.8× the quiet CPU-seconds. A scored acceptance and VM-on have not been run.
- **VERIFIED** ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) matrix, quiet, n=1 per arm): the tick is the first host-time leak in VM-off
  early boot. Pacing it moved the first divergence from record 13 to 188,697, where DEC was the
  next leak. **SUSPECTED:** with TB/DEC also armed, an exploratory, unregistered pair was
  `IDENTICAL-OVER-BUDGET` over 800k records, with VIA T1 as the next value leak
  ([#1950](https://github.com/khawkins98/NewSheep/issues/1950)).
- **SUSPECTED, not tested:** that either clock fixes [#1608](https://github.com/khawkins98/NewSheep/issues/1608) on VM-on. [#1937](https://github.com/khawkins98/NewSheep/issues/1937) has a quiet-host bomb,
  so load is not necessary for [#1937](https://github.com/khawkins98/NewSheep/issues/1937).
  ⚠ *2026-09-26:* [#1937](https://github.com/khawkins98/NewSheep/issues/1937) is not a clock effect. Its cause is the NanoKernel's lazy register switch
  running with no FP/Vector Unavailable trap ([#2051](https://github.com/khawkins98/NewSheep/issues/2051), [#2053](https://github.com/khawkins98/NewSheep/issues/2053); gate A/B pre-`[SYSV]` U 4/11 vs VF 0/13,
  [result](https://github.com/khawkins98/NewSheep/issues/2051#issuecomment-5843724541)), and [#1608](https://github.com/khawkins98/NewSheep/issues/1608) was re-closed as answered.

<!-- CLAIM-REF: 1938-SIGSTOP-WEDGE-PARKS-IN-NK-MEMRETRY status=WITHDRAWN -->
<!-- CLAIM-REF: 1938-VIA-POSTEXPIRY-FIXES-THE-WEDGE status=WITHDRAWN -->
**Status, 2026-09-25** (ROM 9.0.1 × VM off × q314 COW, binary `be0115439`, clock unarmed):

- **VERIFIED: the only load stimulus that has changed a guest outcome is unarmed VM-off periodic
  SIGSTOP**, and it wedges the boot in the Trampoline's bus-clock calibration (`MacOS.elf`
  `0x0020fea0`, codex row), before the NanoKernel starts. ⛔ The earlier location "NK MemRetry tail
  `0x00f1591c`" was an exit snapshot taken after recovery and is withdrawn (ledger
  `1938-SIGSTOP-WEDGE-PARKS-IN-NK-MEMRETRY`). The unarmed 50/50 count is 7/10, not 3/8.
- **VERIFIED (counts, n=3 per cell), model SUSPECTED: it is a resonance with guest-visible time
  jumps, not a rate or stall-size effect**
  ([sweep](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5830445443)). 50/50
  wedged 2/3 and 30/60 3/3, while 200/200, 80/20 and 5/5 were clean 0/3. `NS_TIME_SCALE=2` with no
  stops was clean 3/3, so rate is innocent. The loop exits only on two equal consecutive VIA T1
  readings; a stop that straddles a DEC zero-crossing corrupts alternate passes. A bounded step is
  therefore sufficient in principle, and its `max_step` must be ≤ 2 ms (model), not "the smallest
  wedging stop". Every wedge recovered after the stimulus ended.
- ⛔ **Making VIA T1 count on after expiry is not a fix for this wedge** (ledger
  `1938-VIA-POSTEXPIRY-FIXES-THE-WEDGE`): the stuck-at-0 read is the loop's escape. It stays a
  fidelity change to measure separately. SUSPECTED: a `v = 0` exit yields a bogus BusClockRateHz.
- **Not the VM-on bomb.** In all 16 VM-on OLD/NEW runs the calibration took a normal 3–12 T1CL reads;
  `=work` still bombs at about the flags-off rate (about 5/16 vs 5/15); `[TICK-HEALTH]` resyncs do not
  separate bombs from READY runs. The time signature in [#1937](https://github.com/khawkins98/NewSheep/issues/1937) is a timebase *value* stored in memory,
  not the timing of an event ([review](https://github.com/khawkins98/NewSheep/issues/1937#issuecomment-5831002853)).
- **SUSPECTED:** an idle `=work` guest runs at 0.919–0.940 of wall on retained receipts, and under an
  armed clock `[GUEST-CLOCK] host_us`, `[TICK-HEALTH]` and Speedometer are measured in paced time, so
  they cannot see a slow armed clock ([#1995](https://github.com/khawkins98/NewSheep/issues/1995#issuecomment-5828078538)).
  `SheepShaver/tools/diagnostics/ss-input-latency.py` is host-timed and still valid.
- **Host state leaks into early boot:** before about t=1.35 s the guest timebase equals host uptime
  (tb_now about 399,241 s, rising run to run). That belongs to the determinism track.

**Historical acceptance, 2026-09-26 (and subsequent default-ON flip):** `NS_GUEST_CLOCK=clamp`
([#2048](https://github.com/khawkins98/NewSheep/issues/2048)) landed default-off on 2026-09-26, passed all four pre-registered VM-off criteria (9/9 clamp
stimulus arms CLEAN, quiet `guest_per_wall` 0.99985–0.99998;
[result](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5834982329)), and was
flipped **default-ON** by [#2073](https://github.com/khawkins98/NewSheep/pull/2073) after the audio
e2e and input-latency checks (`GUEST_CLOCK_MODE_CLAMP` in `SheepShaver/src/include/guest_clock.h`,
matching the default section above; `NS_GUEST_CLOCK=host`/`0`/`off`/`false`/`no` opts out, and an
unset `NS_GUEST_CLOCK` beside `NS_VIRT_TICK`/`NS_VIRT_TB` resolves to `host`).
`NS_VIA_TIMER_POSTEXPIRY` ([#2069](https://github.com/khawkins98/NewSheep/issues/2069)) is default-on since 2026-09-26 (`=0` opts out), as a 6522
fidelity switch only; its guest-visible effect is pre-registered in [#2066](https://github.com/khawkins98/NewSheep/issues/2066) and UNMEASURED.

### Precedent

QEMU's default TCG mode drives the guest's virtual clock from host time, which is also the
underlying time base here (with `clamp` capping whole-process freezes by default since [#2073](https://github.com/khawkins98/NewSheep/issues/2073), and
`NS_GUEST_CLOCK=host` restoring the unclamped host clock).
[`-icount`](https://www.qemu.org/docs/master/devel/tcg-icount.html) derives it from instructions
retired, and it is deterministic only with a fixed shift and `sleep=off` (idle warps to the next
deadline). The adaptive `shift=auto` mode is not deterministic, and record/replay logs
checkpoints to compensate. Dolphin's CoreTiming schedules events in CPU
cycles and has the JIT decrement a downcount per block. Slice-granular timebase reads were off by
up to 20,000 cycles until [dolphin#3601](https://github.com/dolphin-emu/dolphin/pull/3601).
`NS_VIRT_TICK`/`NS_VIRT_TB` is the icount analogue. `=work` is closer to Dolphin's cost-weighted
cycles, with weights calibrated per lane.

### Decision

- **Load-insensitivity (revised 2026-09-25, maintainer decision,
  [#1938](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5828243539)): a wall clock
  with a bounded step.** At the `vclk_host_now_ns` seam, `guest = prev + min(wall − prev_wall,
  max_step)`, monotone and published to other threads as the `=cpu` glue does; the RTC stays on host
  time. On a quiet host guest time equals wall, so idle, input, audio and the existing instruments stay
  real-time; under contention it is a slower Mac; a freeze contributes at most `max_step`. Its known
  costs: a long single host operation loses its excess, and a guest path that wedges on rate rather
  than on a jump is not fixed (the sweep found none). `max_step` ≤ 2 ms from the sweep. Acceptance:
  SIGSTOP 50/50, 30/60 and 20/20 outcome invariance n=3 with unarmed controls; quiet idle ratio
  1.000 ± 0.5% from a host-side receipt; `make e2e` and the audio e2e; `ss-input-latency.py` A/B;
  Speedometer A/B. Then `ns-loadgate.sh` becomes record-only for functional boots. **Fallback (B):**
  `=cpu` with its idle credit fixed. Clock decisions are **not** gated on VM-on, whose bomb occurs
  flags-off and armed alike.
  ⛔ *Superseded:* the 2026-09-24 decision that `NS_GUEST_CLOCK=work` is the target default. Its
  [#1995](https://github.com/khawkins98/NewSheep/issues/1995) ladder is paused. `=work` and `NS_GUEST_CLOCK_WORK_CEILING` stay as expert switches for the
  determinism/icount track. Why: contention never changed an outcome (above), `=work` needs per-host
  weights with no fit tool in the tree, it runs idle slow, and it makes the real-time instruments
  circular.
- **Historical determinism track, now retired from the roadmap:** its switches stay default off
  ([#1950](https://github.com/khawkins98/NewSheep/issues/1950) with VIA and the pump timers next,
  then [#1951](https://github.com/khawkins98/NewSheep/issues/1951)). It changes guest rates even
  on a quiet host: nap warps ran the armed tick about 1.75× wall, and the nominal composition
  about 7×. Neither track is a precondition for the other.

**What this does not buy.** It is not faster emulation: a loaded host looks like a slower Mac,
and wall time to Finder still grows. The weights are host-specific, so on a faster core, guest
time runs slower than wall on a quiet host. Under `=work`, JIT compile and device emulation earn
no guest time. It is not determinism, and it will not close a run-to-run race such as [#1937](https://github.com/khawkins98/NewSheep/issues/1937).
The former plan to move harness caps to guest time or ordinals is not a current blanket
requirement. Host monotonic deadlines remain safety bounds; [#2003](https://github.com/khawkins98/NewSheep/issues/2003) owns bounded installer
progress/timeout semantics.

## NewWorld settings memory (native NVRAM)

A NewWorld Mac keeps PRAM/NVRAM in flash. Mac OS 9.2.2 reaches it through the ROM's own Core99
NVRAM plugin. Without a device behind that plugin, the v02.28 guest's NVRAM service stays null,
and every PRAM read returns zero. The legacy host XPRAM file is not read on this path. [#2681](https://github.com/khawkins98/NewSheep/issues/2681)
added a native NVRAM layer that sits beside the `NewWorldMachine` devices. It is not part of
that composition owner. One switch (`NS_NVRAM_NATIVE_WIRE=1`) composes it, and only for the
exact universal v02.28 ROM:

- **Firmware side.** Before Mac OS starts, the Trampoline's OF `nvram` calls go to a bounded
  adapter over the device. The last OF call, `quiesce`, hands the device to the native side.
- **Native side.** A virtual Micron flash chip is mapped at `[ff004000,ff008000)` through one
  protected page and MMIO. A background worker writes whole-bank checkpoints to a per-Mac Store
  (`nvram-state/` in the VM bundle). Quit and Restart drain that worker.
- **Launch side.** The launcher holds the bundle's storage lease and passes it to the emulator
  as an inherited descriptor plus `--nvram-*` arguments. The emulator refuses to start on any
  mismatch or damaged Store; it never reformats over one.

The emulator switch stays off unless a launcher sets it. Since [#2759](https://github.com/khawkins98/NewSheep/issues/2759), SheepStation's per-Mac
**Remember PRAM settings** sets it: on for every eligible 9.2.2 Mac (an older one gets its device at
its next cold start) unless the user chose Off. It was
accepted on universal 9.2.2 x v02.28 x hybrid (guest VM declined), later on Coherent VM-on
(10/10, [#3422](https://github.com/khawkins98/NewSheep/issues/3422)), and it is regression-tested by
`make e2e-nvram` and the golden journey.
Diagram, lifecycle, switches, measured scope and doc map:
[`newworld-boot/NVRAM.md`](newworld-boot/NVRAM.md).

## App and display processes

SheepStation runs one supervisor app plus one engine process per running Mac, the same
one-worker-per-VM model as UTM, Parallels and VirtualBox ([#3816](https://github.com/khawkins98/NewSheep/issues/3816)):

- **SheepStation (Tauri)** is the supervisor: Library, setup, settings, media and Work Disk
  management, software staging, native Rust boot admission and disk-helper operations (retiring
  bundled CPython from `.app` bundles), Guest Tools and update banners, confirmation dialogs,
  snapshots and bug reports, opt-in local MCP automation server (`SheepStation/core/src/mcp/`),
  and VM lifecycle over authenticated Unix-socket RPC. It opens no console WebView for a running Mac.
- **`SheepStation Machine.app` (SDL3)** wraps the `SheepShaver` engine and owns the guest display
  (Metal on macOS), keyboard and pointer capture, cursor, clipboard, audio, fullscreen and HiDPI
  scaling. It sends close, resize, file-drop and menu events back over the same RPC. It hosts no
  external MCP listener (keeping JIT and TCC entitlements isolated from automation clients).

The engine stays a child process because the JIT and Coherent Memory depend on fixed guest address
arenas (`NATMEM_OFFSET`, `NATMEM_EMU`) and on fault handlers for MMIO and guest paging, and because
it keeps the JIT entitlement off the WebKit UI and isolates a guest crash to one Mac. Two windows
replace embedding because neither AppKit nor Wayland supports general cross-process child-window
embedding. Dialogs stay in the Tauri window rather than an in-SDL overlay such as Dear ImGui, which
would add a dependency and license surface, have no VoiceOver support, and conflict with pointer
and keyboard capture. B1's authenticated shared-memory frame snapshot (`METHOD_CONSOLE_FRAME`)
survived the switch and feeds Library thumbnails, bug-report screenshots, MCP `capture_frame`,
and the default `shm` E2E `RpcConsole` transport (`#156`, replacing `vncdotool`).

In the one matched comparison before the switch (2026-12-06, 9.2.2 / `v02.28` / 256 MiB Coherent,
guest VM off, Rage128Ps at 800×600×32, a 10 s Finder title-bar drag, n=1 per arm), standalone SDL3 drew a Finder drag at 48.7 Hz against 24.9 Hz for the managed noVNC console,
with about 356 MiB less memory and 25 percentage points less CPU. Dropping noVNC also let the engine
remove `libvncserver` and OpenSSL completely
([#3740](https://github.com/khawkins98/NewSheep/issues/3740)). The full plan, measurements and
retired Metal prototypes are in the [SDL3 console plan](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/planning/2026-12-06-SDL3-CONSOLE-ARCHITECTURE-PLAN.md).

## SheepStation Native Services

**SheepStation Native Services** are selective, host-native implementations of classic Mac OS
operations that preserve guest-visible application behavior while taking advantage of modern
hardware and operating system capabilities (see the formal definition in
[`GLOSSARY.md`](GLOSSARY.md#the-project-and-its-tools) and the detailed 6-axis contract companion
in [`dev/NATIVE-SERVICES-ARCHITECTURE.md`](dev/NATIVE-SERVICES-ARCHITECTURE.md)).

### Three architectural layers: CPU execution, machine emulation, and Native Services

Keeping these three responsibilities distinct prevents over-emulating hardware when a narrow
service suffices, and prevents bypassing Mac OS 9 state ownership when the guest OS must stay in
charge:

| Layer | Responsibility | Primary source paths |
|---|---|---|
| **CPU execution** | Translates and executes PowerPC instructions (plus Apple's ROM 68k engines as ordinary guest PPC) and reconciles guest virtual addresses under Coherent Memory. | [`ppc-jit.cpp`](../SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp), [`ppc-cpu.cpp`](../SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp), [`guest_xlate.h`](../SheepShaver/src/include/guest_xlate.h) |
| **Machine emulation** | Models the bounded `PowerMac3,1` / Core99 hardware devices Mac OS 9.2.2 expects (OpenPIC, VIA/Cuda/PMU, KeyLargo ATA/ATAPI + DBDMA, OHCI USB HID, AWACS/Screamer audio, GMAC Ethernet, Rage 128 Pro / SheepStation Display BAR0, Open Firmware CI, Micron flash NVRAM). | [`SheepShaver/src/machine/`](../SheepShaver/src/machine/), [`dev_ata.cpp`](../SheepShaver/src/machine/dev_ata.cpp), [`dev_awacs.cpp`](../SheepShaver/src/machine/dev_awacs.cpp), [`dev_gmac.cpp`](../SheepShaver/src/machine/dev_gmac.cpp), [`dev_display.cpp`](../SheepShaver/src/machine/dev_display.cpp), [`dev_ati_rage128_probe.cpp`](../SheepShaver/src/machine/dev_ati_rage128_probe.cpp) |
| **Native Services** | Delegates individual classic Mac OS operations to host C++/Objective-C++ backends while Mac OS 9 retains control of application state, window/port ownership, and guest fallback. | [`emul_op.cpp`](../SheepShaver/src/emul_op.cpp), [`rom_patches.cpp`](../SheepShaver/src/rom_patches.cpp), [`thunks.cpp`](../SheepShaver/src/thunks.cpp), [`gfxaccel.cpp`](../SheepShaver/src/gfxaccel.cpp), [`nqd_geometry.h`](../SheepShaver/src/include/nqd_geometry.h), [`opengl_spike/`](../SheepShaver/src/opengl_spike/), [`clip_macosx64.mm`](../SheepShaver/src/MacOSX/clip_macosx64.mm), [`extfs.cpp`](../SheepShaver/src/extfs.cpp) |

### Boundary mechanisms and explicit non-dispatcher stance

Today's Native Services enter the host through four concrete mechanisms already present in the
engine:

1. **EmulOps and patched A-traps:** Reserved 68k F-line opcodes (`M68K_EMUL_BREAK + selector` in
   [`emul_op.h`](../SheepShaver/src/include/emul_op.h), dispatched in
   [`emul_op.cpp`](../SheepShaver/src/emul_op.cpp)) wired at patched ROM trap sites such as
   `ZeroScrap` (`0xa9fc`), `PutScrap` (`0xa9fe`), and `GetScrap` (`0xa9fd`)
   ([`rom_patches.cpp`](../SheepShaver/src/rom_patches.cpp)), ExtFS (`OP_EXTFS_COMM` /
   `OP_EXTFS_HFS`), `OP_IDLE_TIME`, and `OP_DEBUG_STR` (`0xfe67`), plus the standalone `0xfe7f`
   Hibernate opcode ([`sheepshaver_glue.cpp`](../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)).
2. **NativeOps and resident `SheepMem` thunks:** PowerPC native selectors registered in
   [`thunks.cpp`](../SheepShaver/src/thunks.cpp) and dispatched by
   `sheepshaver_cpu::execute_native_op()`
   ([`sheepshaver_glue.cpp`](../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)), invoked through
   guest transition vectors (`TVector`s) or resident `SheepMem` trampolines
   (`ensure_resident_bridge_built()` in [`gfxaccel.cpp`](../SheepShaver/src/gfxaccel.cpp)).
3. **Guest libraries and driver hooks:** Optional or adapter-scoped guest code that enters host
   C++ at a narrow API seam while preserving guest fallback: the SheepRazor v0.2.2 CFM
   `OpenGLLibrary` calling `NATIVE_OPENGL_SPIKE` via low-memory entry word `0x28e0`
   (`XLM_OPENGL_SPIKE`), and the `SheepStation Display` NDRV registering `NQDMisc(6)` hooks for
   bounded 16-bit and 32-bit QuickDraw operations.
4. **Host backends:** Platform-native implementations behind those seams, including SDL3
   GPU/Metal ([`rave_gpu.cpp`](../SheepShaver/src/opengl_spike/rave/rave_gpu.cpp),
   [`video_sdl3.cpp`](../SheepShaver/src/SDL/video_sdl3.cpp)), macOS pasteboard and
   CoreFoundation ([`clip_macosx64.mm`](../SheepShaver/src/MacOSX/clip_macosx64.mm),
   [`clip_import_queue.h`](../SheepShaver/src/MacOSX/clip_import_queue.h)), and host filesystem
   services ([`extfs_macosx.cpp`](../SheepShaver/src/MacOSX/extfs_macosx.cpp)).

**No mandatory common dispatcher exists today.** `EmulOp`, `NativeOp`, QuickDraw `NQDMisc(6)`
hooks, and Hosted OpenGL each keep their own direct entry point and contract. SheepStation
deliberately defers any shared Native Services runtime dispatcher or generic bridge abstraction
until at least two distinct services prove identical boundary mechanics (for example, identical
page validation, handle lifetime, and fallback semantics) on measured workloads.

### Implemented architecture vs. proposed design

The table below separates native services currently implemented in the repository from
prospective candidates under evaluation in issue #205 Section 9.

| Status | Service | Guest entry and host path | Fallback and disable control |
|---|---|---|---|
| **Implemented architecture** | **QuickDraw 2D acceleration (`SheepStation Display`)** | `NQDMisc(6)` resident `SheepMem` TVectors (`NATIVE_NQD_BITBLT_HOOK`, `NATIVE_NQD_FILLRECT_HOOK`, `NATIVE_NQD_BITBLT`, `NATIVE_NQD_FILLRECT`) in [`gfxaccel.cpp`](../SheepShaver/src/gfxaccel.cpp) and [`nqd_geometry.h`](../SheepShaver/src/include/nqd_geometry.h); bounded 16-bit and 32-bit `FillRect` and `srcCopy` `BitBlt` (`>= 64` px). | Stage-1 pre-write decline returns to stock QuickDraw; Stage-2 pure-guest PPC (`MSR[DR]=1`) loop prevents dropped draws; disabled via `NS_SHEEPSTATION_DISPLAY_ACCEL=off` or `Standard Display`. |
| **Implemented architecture** | **Hosted OpenGL Preview** | Opt-in SheepRazor v0.2.2 CFM `OpenGLLibrary` calling `NATIVE_OPENGL_SPIKE` (`XLM_OPENGL_SPIKE` `0x28e0`) -> [`opengl_spike.cpp`](../SheepShaver/src/opengl_spike/opengl_spike.cpp) -> [`gl_context.cpp`](../SheepShaver/src/opengl_spike/opengl/gl_context.cpp) -> SDL3 GPU/Metal with synchronous readback into guest `PixMap` / framebuffer. | Default off (`NS_OPENGL_SPIKE=0`); reversible setup disc restores stock Apple `OpenGLLibrary` and software/ATI renderers. |
| **Implemented architecture** | **Clipboard (`GetScrap` / `PutScrap` / `ZeroScrap`)** | Patched A-traps (`0xa9fc`/`0xa9fd`/`0xa9fe`) -> `OP_ZERO_SCRAP` / `OP_PUT_SCRAP` / `OP_GET_SCRAP` ([`emul_op.cpp`](../SheepShaver/src/emul_op.cpp), [`clip_macosx64.mm`](../SheepShaver/src/MacOSX/clip_macosx64.mm), [`clip_import_queue.h`](../SheepShaver/src/MacOSX/clip_import_queue.h)). | Staged host-to-guest replay avoids nested `Execute68k` interrupt deferral; guest Scrap Manager remains authoritative. |
| **Implemented architecture** | **Shared Folders (`ExtFS`)** | `OP_EXTFS_COMM` / `OP_EXTFS_HFS` ([`emul_op.cpp`](../SheepShaver/src/emul_op.cpp), [`extfs.cpp`](../SheepShaver/src/extfs.cpp), [`extfs_macosx.cpp`](../SheepShaver/src/MacOSX/extfs_macosx.cpp)) with per-call guest buffer validation. | Opt-in per folder; normal HFS/HFS+ ATA volumes stay untouched. |
| **Implemented architecture** | **Guest Tools / UnClassic / Hibernate hooks** | `OP_DEBUG_STR` (`0xfe67`) behind `'SHST'`/`'Baah'` guard (`0x2860`/`0x2864`) and `0xfe7f` Hibernate ([`emul_op.cpp`](../SheepShaver/src/emul_op.cpp), [`sheepshaver_glue.cpp`](../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp), [`dev/UNCLASSIC.md`](dev/UNCLASSIC.md)). | Guarded by host signature; inert on real Macs and unpatched emulators; Guest Agent and UnClassic are opt-in. |
| **Proposed design (prospective)** | **Sound Manager mixing and format conversion** | Not implemented. Would sit above or beside guest Sound Manager paths only if a measured workload justifies it. | Must establish synthetic PCM timing and guest audio equivalence first, keep guest Sound Manager fallback, and provide a disable switch. |
| **Proposed design (prospective)** | **Selected QuickTime codecs** | Not implemented. Candidate for narrow codec offload only when measured cost or compatibility warrants a specific codec. | Must establish decoded output comparison against guest QuickTime and retain per-codec fallback and disable control. |
| **Proposed design (prospective)** | **Game Sprockets controller and display integration** | Not implemented. Candidate for InputSprocket / DrawSprocket / SoundSprocket integration only after workload need is demonstrated. | Must establish controller event ordering and capture semantics against guest paths and remain disableable. |

### Native Service invocation flow

Every native service validates inputs and guest page mappings before any visible write so an
unsupported or unmapped call declines cleanly to guest execution without duplicating side effects.

```mermaid
flowchart TD
    G["Guest entry (app, Toolbox, CFM library, or NQDMisc hook)"]
    E["Boundary crossing (EmulOp, NativeOp, or resident SheepMem stub)"]
    V["Pre-write validation (ABI, big-endian decode, alignment, bounds, guest_xlate_data page check)"]
    D{"Supported and all required guest pages valid?"}
    FB["Safe guest fallback (decline before any visible write; stock Mac OS 9 runs unmodified)"]
    H["Host execution (host-owned staging, SDL3 GPU, or host backend)"]
    S{"Post-admission state still valid? (mode gen, driver armed, pages mapped)"}
    R["Checked result propagation (validated guest write, return registers, GL/AGL/OS status)"]
    P["Explicit recovery path (Stage-2 pure-guest PPC loop, or clean host rollback with error status)"]
    RET["Return to guest (caller registers, MSR/HLE scope, and execution state restored)"]

    G --> E
    E --> V
    V --> D
    D -- "No" --> FB
    FB --> RET
    D -- "Yes" --> H
    H --> S
    S -- "Yes" --> R
    R --> RET
    S -- "No" --> P
    P --> RET
```

### Compatibility verification flow

Correctness of both guest-only operations and accelerated Native Services is verified by running
an identical, trap-free guest probe binary (writing ordinary guest files, with zero emulator
traps) across original hardware and SheepStation arms, feeding raw outputs into a versioned
comparator and an explained-difference catalogue.

```mermaid
flowchart LR
    PROBE["Trap-free guest probe binary (identical build, ordinary guest file output)"]
    HW["Original PowerPC Mac OS 9.2.2 hardware (reference recording; UNMEASURED until captured)"]
    FALL["SheepStation guest implementation (fallback / unaccelerated arm)"]
    ACCEL["SheepStation native acceleration (accelerated arm, where available)"]
    OBS["Raw observations + arm metadata (probe hash, ROM, VM, drivers, active route)"]
    CMP["Versioned comparator (normalizes only documented variable fields)"]
    CAT["Explained-difference catalogue (probe, profile, field, expected vs. observed, rationale, review trigger)"]
    PASS["PASS (exact match or active catalogued exception)"]
    FAIL["FAIL (unexplained difference or obsolete exception that no longer occurs)"]

    PROBE --> HW
    PROBE --> FALL
    PROBE --> ACCEL
    HW --> OBS
    FALL --> OBS
    ACCEL --> OBS
    OBS --> CMP
    CAT --> CMP
    CMP -- "All diffs explained and active" --> PASS
    CMP -- "Unexplained diff or stale exception" --> FAIL
```

Full per-path source citations, the 6-axis boundary contract (endianness/alignment, 68k/PPC
calling conventions and Mixed Mode, guest VM page access order, relocatable `Handle`s vs. opaque
host IDs, callbacks/reentrancy/restored state, and pre-write validation plus post-side-effect
recovery), and three concrete anchor specifications live in
[`docs/dev/NATIVE-SERVICES-ARCHITECTURE.md`](dev/NATIVE-SERVICES-ARCHITECTURE.md).

## Host–guest boundary

The host reaches the guest without guest cooperation through keyboard injection (ADB, drained on the
60 Hz VBL tick) and pointer input through the emulated USB OHCI HID mouse, the New World default
([`USB-OHCI.md`](newworld-boot/USB-OHCI.md); `mousebus=adb` is the fallback), direct guest-RAM reads and writes (`ReadMacInt*`/`WriteMacInt*`,
`Mac2HostAddr`), ROM and A-trap patches that vector to host C++ through EmulOps, timer-queue
replacement, and staged media inserted through the ATAPI media-change path (drag-and-drop and the
file picker share `stageAndInsert()`). Patched traps carry guest-to-host operations such as
clipboard `GetScrap`/`PutScrap`, ExtFS calls on the `Unix` volume, `OP_IDLE_TIME` from
`SynchIdleTime`, `DebugStr`, and QuickDraw acceleration hooks. Clipboard behaviour and its test
lane are in [`SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md). The `styl` export names
only the fixed classic font families, and the export still calls the Script Manager
(`MacDefaultTextEncoding`) nested inside `OP_PUT_SCRAP`. Low-memory globals the host reads for UI
state are in [`UI-INTROSPECTION.md`](../SheepShaver/docs/UI-INTROSPECTION.md); a wider table of
readable globals (`CurApName`, `MenuList`, `Time` and others) is in the retired
[host–guest channels reference](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/planning/HOST-GUEST-CHANNELS.md#3-guest-os-structures-readable-from-host).
Guest Tools also call three `0xfe67` interfaces directly, plus the `0xfe7f` Hibernate trap:

- **Settings and Get Classic Software** send Pascal-string commands through
  [`OP_DEBUG_STR` (`0xfe67`)](../SheepShaver/src/emul_op.cpp). The Settings handler validates its
  allowlisted requests, rate-limits actions before queueing them, and returns status in
  `D0`–`D3`. [Settings PR #43](https://github.com/khawkins98/SheepStation/pull/43)
- **Testbench Verdict Channel (`[SHEEPSTATION-TESTBENCH]`)** also reuses
  [`OP_DEBUG_STR` (`0xfe67`)](../SheepShaver/src/emul_op.cpp) rather than adding an EmulOp
  selector, gated on `NS_TESTBENCH=1` (design precedent: Frodo 4.5, Christian Bauer / cebix).
  A guest tool queries the per-run nonce (`[SHEEPSTATION-TESTBENCH]nonce`, packed in `D0`–`D3`
  with zero guest RAM writes) or sends `[SHEEPSTATION-TESTBENCH]rc=<0-49> nonce=<X>`; the host
  prints `[TESTBENCH] rc=<N> nonce=<X>`, sets process exit code `200+N` via
  `NSSetFatalExitCode()`, and requests unwind via `RequestHostForceQuit()`. Without
  `NS_TESTBENCH=1`, `[SHEEPSTATION-TESTBENCH]` payloads are ignored without quitting.
- **Cooperative Guest Agent (`[SHEEPSTATION-AGENT]`, `#158` / `#159`)** runs as an opt-in
  background-only Mac OS 9 application (`SheepStation Agent`, creator `'NSGA'`, unchecked by
  default in Guest Tools v14) behind the `'SHST'`/`'Baah'` guard. Only when explicitly armed per
  Mac and per session (`NS_GUEST_AGENT_ARM=1` + `NS_GUEST_AGENT_NONCE`), it polls the host over
  `OP_DEBUG_STR` (`0xfe67`) at idle and executes an allowlisted Apple Event verb set (`open`,
  `quit` refusing Finder `'MACS'`, `activate`, `list Finder windows`), `read` for folders and
  files on local HFS and HFS Plus disks, and `run_script` for AppleScript execution (refused while
  a writable Shared Folder is mounted), inside genuine Process Manager
  context (`AESend` bounded to `120` ticks; scripts bounded to `100`–`30_000` ms). Clients reach it via `RPC_METHOD_GUEST_AGENT_REQUEST`
  (`75`). Because Mac OS 9 has no process isolation, agent replies carry `trust="guest-cooperative"`,
  are setup/convenience signals only, and are refused by gate verdict helpers
  (`SheepShaver/tools/tests/test_gate_verdict_boundaries.py`).
- **Finder Hibernate** uses [`0xfe7f`](../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)
  on NewWorld. The guest extension probes support and requests Hibernate through registers.
  The engine handles it before regular EmulOp dispatch and defers the `hibernate_requested`
  event to the host app. [Hibernate PR #50](https://github.com/khawkins98/SheepStation/pull/50)
- **Host-presence guard:** Before executing `0xfe67` or `0xfe7f`, Guest Tools and
  `TestbenchReport` verify SheepStation's 8-byte signature in guest logical low memory:
  `'SHST'` at `0x2860` (`XLM_SHEEPSTATION_SIG`) and `'Baah'` at `0x2864`
  (`XLM_SHEEPSTATION_SIG2`, published through `vm_guest_buffer_host_access_ex` once
  `SysVersion` is initialized, leaving `0x2800` untouched for NewWorld's NanoKernel branch;
  design precedent: Bill Cavalieri, `sheepforce` `2df196c6c3`, design only) so real Macs,
  QEMU, DingusPPC, and unpatched SheepShaver builds never receive an F-line trap
  (`dsLineFErr`) or unhandled `DebugStr`.

Installed guest tools can outlive their installer disc. Preserve both calling conventions
if their implementations are consolidated. The guest-generated code test runs in the offline
JIT harness without adding a guest-to-host interface. [JIT test PR #59](https://github.com/khawkins98/SheepStation/pull/59)

### In-app MCP server and capability tiers (`#154`, `#160`-`#162`)

`SheepStation.app` embeds a Tauri-free Rust MCP core (`SheepStation/core/src/mcp/`, shared
with the dev/CI `mcp-headless` binary) that translates MCP JSON-RPC 2.0 requests into the same
`NS_CONSOLE_OWNER_PID`-bound engine RPCs (`SheepShaver/src/Unix/rpc.h`) used by `RpcConsole`. The server is
off by default, starts a `0600` Unix domain socket (reached via `mcp-stdio-bridge`, zero TCP/HTTP
listeners) only when at least one Mac enables **Allow automation (MCP)**, enforces per-client
pairing tokens (`ssmcp_v1_...`), per-capability user consent (separating `share_screen` from
`observe_ui`), persistent audit logging, immediate revocation, user-input-wins pause priority, and
compile-time exclusion of dev-only memory/register tools (`mcp-dev-tools` off in releases).

What to press, and what a snapshot means, is decided in `SheepStation/core/src/driver/`, which does no
I/O. MCP calls it directly. The Python tests load it for menu rows through `SheepStation/driver-ffi`,
which the app does not ship. [`MCP-SERVER-DESIGN.md`](dev/MCP-SERVER-DESIGN.md) lists what is shared.

All guest-driving tools keep three capability tiers distinct:
1. **Host-observed, read-only (witness-grade):** plain `UI_SNAPSHOT` (`17`), `VOLUME_LIST` (`37`),
   `INPUT_CURSOR_POINT` (`41`), `CONSOLE_FRAME` (`46`) SHM, `SUBSCRIBE_EVENTS` (`48`),
   `GET_WINDOW_FRAME` (`51`), `GET_VM_SLEEP` (`61`), `GET_SNAPSHOT_STATUS` (`66`),
   `GET_SEAMLESS` (`68`), `GET_MEDIA_CAPTURE` (`70`), `EXTFS_LIST_ROOTS` (`71`), `GET_STATS` (`14`).
2. **Host-initiated guest queries (witness-grade only with nonce, guards, receipts, and named-arm
   qualification):** `UI_SNAPSHOT` with `ownership:"foreground-v1"` or `processes:"census-v1"`.
3. **Guest-cooperative (setup/convenience only; never a gate verdict):** `SheepStation Agent` verbs
   over `RPC_METHOD_GUEST_AGENT_REQUEST` (`75`).

### Limits that hold without a guest agent (and remaining bounds with one)

Without the opt-in Guest Agent installed and armed (during boot, crashes, or when MCP automation is
disabled), host-side limits still hold:

- `Execute68kTrap()` and `ExecuteNative()` run only inside an EmulOp handler, so the host cannot
  interrupt the guest at an arbitrary point and call a Toolbox routine.
- Only traps whose dispatch vector can be located are interceptable. Calls through direct PPC
  function pointers (CFM imports, C++ vtables in shared libraries) are not, without patching every
  call site; Mixed Mode 68k trap dispatch is fully interceptable.
- A reusable exchange image has one writer at a time, so host-side staging into it happens while
  the Mac is stopped (the Managed Exchange Disk workflow, [#951](https://github.com/khawkins98/NewSheep/issues/951)/[#956](https://github.com/khawkins98/NewSheep/issues/956)).
- Host files lose HFS-specific metadata (resource forks, Finder flags) unless ExtFS maps it to
  xattrs or sidecars; the mapping is incomplete.
- Printing would need a whole replacement printer driver backed by EmulOps.

Even with the Guest Agent installed and armed, it runs only after Finder is up, enforces a strict
verb allowlist (no raw Apple Event passthrough; `read` only reads local HFS and HFS Plus disks
without changing files; `run_script` requires the separate session-only `run_scripts` consent and
is refused while a writable Shared Folder is mounted), and never provides gate verdicts. Host-side introspection and `DSErrCode [$AF0]` remain the tools for
boot walls, crashes, and undrawn system errors.

**Classic's host-call layer (BAL) stays dormant on retail 9.2.2, and must stay that way.** Retail
Mac OS 9.2.2 carries consumers of Apple Classic's Blue Abstraction Layer (`$FE22` calls in the ROM
file's and System's resources, weak imports of `BlueAbstractionLayerLib` in native code), but each
is gated by Gestalt `'bbox'` bit 0. The retail ROM never defines `'bbox'`: the decoded v02.28 image
contains no `'bbox'` bytes, while the Classic ROM's 68k MainCode contains 5. So a boot that leaves
`'bbox'` undefined runs none of those calls and needs no BAL provider; host services belong at the
retail hook sites instead. Defining `'bbox'` would switch retail code onto Classic paths whose
native call sites do not check for a missing library
([#2847](https://github.com/khawkins98/NewSheep/issues/2847) S-B; the consumer census and gate
pattern come from the private S-B report and were not re-derived here).

## Apple Silicon constraints

- **Executable memory:** JIT code-cache allocation uses `MAP_JIT`; emission is bracketed by
  `pthread_jit_write_protect_np()` and followed by instruction-cache invalidation.
- **Address space:** macOS arm64 cannot use classic low-4GB `REAL_ADDRESSING`, so SheepStation uses
  `DIRECT_ADDRESSING` with a high `NATMEM_OFFSET`.
- **Host detection:** Darwin reports Apple Silicon as `arm-apple-darwin*`; configure routing must
  accept `arm` as well as `aarch64`.
