# Where SheepStation sits

SheepStation targets **Mac OS 9.2.2 on Apple Silicon** through a native macOS app and a PPC-to-ARM64
execution path. The goal is thin, fast emulation with substantial guest execution optimizations
and ATI graphics. Classic Mac OS remains guest PowerPC software.

**Choose QEMU for broad compatibility through a conventional full-machine model. Choose SheepStation
for an optimized Mac OS 9.2.2 experience.** QEMU documents complete PowerMac system models in its
[board guide](https://www.qemu.org/docs/master/system/ppc/powermac.html); this recommendation
reflects architectural scope, not a measured application-compatibility ranking. QEMU also has
a JIT, and no comparative speed factor is claimed here.

Other Classic Mac OS releases are
[softly deprecated, best effort](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy).
Existing OldWorld and other admitted NewWorld paths remain available without becoming equal
product targets. Planned optimizations and graphics features still need their own acceptance
evidence.

For the fork lineage, see
[`UPSTREAM-LINEAGE-SYNC.md`](UPSTREAM-LINEAGE-SYNC.md). For the exact live engineering frontier,
see the RIGHT NOW box in [`HANDOFF.md`](dev/HANDOFF.md); volatile status is not duplicated here.

## What is available, and what is planned

| Boundary | Status |
|---|---|
| **Available now** | Universal Mac OS 9.2.2 with its media-supplied v02.28 ROM, Coherent Memory with guest Virtual Memory following the Mac's own setting ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)) and managed ATI Rage128Ps is the supported product setup. SheepStation supplies installation, VM management and the embedded Console when built from source. Other releases retain softly deprecated, best-effort paths; see the [support matrix](newworld-boot/BOOT-PAIRING-MATRIX.md#product-boot-support) for known bugs and limits. |
| **Historical baseline evidence** | Issue [#381](https://github.com/khawkins98/NewSheep/issues/381)'s [release record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-07-27-381-release-evidence.md) binds the supported host, ROM, media, profile, automated lifecycles, persistence proof, and physical interaction soak. It records the earlier 9.2.1 baseline, not the current product target, and does not establish broad ROM, Mac OS, host, or application compatibility. |
| **Product direction** | Issue [#382](https://github.com/khawkins98/NewSheep/issues/382) owns the more integrated Classic Mac OS experience. Current user-facing capabilities are described in [SheepStation's guide](../SheepStation/README.md); remaining integrations require their own acceptance evidence. |
| **Enhanced substrate** | [`MACHINE-LAYER-PLAN.md` §8](planning/MACHINE-LAYER-PLAN.md#8-enhanced-substrate-parked) records the parked plan for explicitly enhanced, impossible-on-hardware behavior after the faithful baseline (formerly epic [#210](https://github.com/khawkins98/NewSheep/issues/210)). Enhanced behavior must stay named and separate from compatibility claims. |
| **Lifecycle boundary** | NewWorld profiles run authentic **Special → Restart** in-process in the same PID (`ns_newworld_reset_machine()`, `[RESTART-POLICY] mode=same-pid source=default`), qualified across Coherent VM-on/VM-off, installer partition switches, and native NVRAM ([#3360](https://github.com/khawkins98/NewSheep/issues/3360)); the earlier `#460` exit-75 supervisor relaunch path and `NS_NEWWORLD_RESTART` switch are retired (superseding [#443](https://github.com/khawkins98/NewSheep/issues/443)/[#447](https://github.com/khawkins98/NewSheep/issues/447)). Non-NewWorld profiles stop cleanly on guest Restart. These are verified capabilities, not permission to invent unmeasured register, timing, interrupt, or guest-state behaviour. The user-facing statement of the same boundary is in [`../SheepShaver/docs/USER-HANDBOOK.md`](../SheepShaver/docs/USER-HANDBOOK.md). |

## The architectural boundary

Full-machine emulators model CPU, memory, firmware, and devices behind a conventional boundary.
SheepShaver instead patches the Mac OS ROM, translates PowerPC, and supplies selected low-level
host services. SheepStation retains that model while running genuine NewWorld Trampoline/NanoKernel
boot producers: **sequence-faithful, not hardware-faithful**.

- the real Classic Mac OS boot stages execute in order and produce the guest state;
- the machine underneath is a bounded, hybrid `PowerMac3,1`-compatible substrate, not a
  cycle-accurate Sawtooth reproduction;
- host-side shortcuts must not forge values merely to satisfy a guest consumer.

This defines the “faithful baseline”; it is not a universal accuracy comparison with full-machine emulators.

For the runtime model, the OldWorld/NewWorld split, and the measured upstream-source inventory,
see [`ARCHITECTURE.md`](ARCHITECTURE.md).

## Choose by goal

| Project | Choose it when… | Verified project description |
|---|---|---|
| **SheepStation** | You want thin, fast emulation optimized around Mac OS 9.2.2, guest execution and ATI graphics on Apple Silicon. | Thin, host-cooperative substrate; native PPC-to-ARM64 JIT; bounded OF Client Interface and ATI models; exact 9.2.2 support boundary above. |
| **Classic SheepShaver** | You want the established SheepShaver lineage and its traditional OldWorld/HLE model, especially outside SheepStation's deliberately narrow supported envelope. | SheepStation's upstream architecture and compatibility lineage; see the [macemu project](https://github.com/cebix/macemu). |
| **QEMU `mac99`** | You want a general full-system PowerMac emulator, broad QEMU tooling, or a conventional VM boundary. | QEMU documents `mac99` as a complete PowerMac system model with emulated peripherals and OpenBIOS firmware; QEMU's TCG is itself a JIT, so SheepStation makes no “QEMU has no JIT” or unmeasured speed claim. See the [PowerMac board documentation](https://www.qemu.org/docs/master/system/ppc/powermac.html) and [QEMU system-emulation overview](https://www.qemu.org/docs/master/system/introduction.html). |
| **UTM** | You prefer a mature macOS/iOS VM manager around QEMU rather than a SheepShaver-specific product. | UTM describes itself as a full-featured system emulator and VM host based on QEMU; cross-architecture guests use emulation rather than same-architecture virtualization. See the [UTM documentation](https://docs.getutm.app/) and [QEMU backend settings](https://docs.getutm.app/settings-qemu/settings-qemu/). |
| **DingusPPC** | You are researching Power Mac hardware behavior or want an integrated low-level debugger. | Its upstream README calls it experimental, hardware-accuracy-oriented, and currently strongest on several OldWorld machines, while also implementing early NewWorld machines. See [DingusPPC](https://github.com/dingusdev/dingusppc). |
| **PearPC** | You are exploring the historical generic PowerPC platform-emulator path, principally around Darwin, Linux, and PowerPC Mac OS X. | PearPC's official documentation lists those tested guests, a generic PowerPC platform, a portable interpreter, and an x86-only JIT. It does not present Classic Mac OS 9 as its supported focus. See [PearPC's official overview](https://pearpc.sourceforge.net/about.html). |

For broader full-machine compatibility, start with QEMU or a QEMU-based frontend such as UTM.
SheepStation concentrates on a narrower Mac OS 9.2.2 workload and an optimized host-cooperative
runtime. That tradeoff does not promise that every 9.2.2 application or ATI feature works.

## Why the NewWorld Classic Mac OS path is different

On NewWorld Macs, Classic Mac OS runs the System Folder's `Mac OS ROM`: Trampoline, NanoKernel,
68k emulator, and Toolbox. PowerPC Mac OS X boots Open Firmware → BootX → XNU instead, so its boot
evidence does not establish the Classic Mac OS 9 NewWorld sequence.

SheepStation implements a minimal Open Firmware Client Interface and checks its published property
values against a static real-`PowerMac3,1` Open Firmware dump. QEMU remains a behavioral oracle for
the portions its `mac99`/OpenBIOS environment can observe, not an oracle for real Apple firmware or
every MMIO address. The detailed boundary and current gaps are in
[`newworld-boot/OF-CI-FIDELITY.md`](newworld-boot/OF-CI-FIDELITY.md).

## Terminology

- **SheepStation:** the project, its native macOS app, and the SheepStation engine inside it. Why
  some names still say NewSheep or SiliconSheep: [Glossary](GLOSSARY.md#the-project-and-its-tools).
- **SheepShaver:** the PowerPC emulator executable and thin-substrate lineage SheepStation extends.
- **Classic Mac OS:** the guest operating systems through Mac OS 9, distinct from modern **macOS**.
- **Faithful baseline:** the evidence-bound profile that runs the authentic guest producers; it is
  sequence-faithful, not a claim of complete hardware fidelity.
- **Enhanced profile:** future, explicitly labeled behavior that may exceed or depart from real
  hardware; it must not be marketed as compatibility with the faithful baseline.
