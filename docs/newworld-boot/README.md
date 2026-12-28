# NewWorld boot references

How SheepStation boots Mac OS 9.2.2 through Apple's New World ROM: Open Firmware, Trampoline,
NanoKernel, the 68k emulator and the devices they talk to. These are engine references for
contributors; users want the [User Handbook](../../SheepShaver/docs/USER-HANDBOOK.md) instead.
[`docs/README.md`](../README.md) says which document owns which fact.

Several pages grew out of 2026 boot investigations and may contradict a newer measurement; trust a
page's own status line where it has one, and the
[falsification ledger](../dev/FALSIFICATION-LEDGER.md) for withdrawn claims. Anything a source comment, test or tool cites is a live contract, so check the code before
treating a claim as historical.

The emulated machine is a PowerMac3,1-compatible hybrid (UniversalInfo `0x3035`), not a chip-accurate
model; it deliberately keeps Cuda (`via-cuda`) rather than the real machine's `via-pmu-99`. See
[`CORE99-MACHINE-DESCRIPTION.md`](../planning/machine/CORE99-MACHINE-DESCRIPTION.md). The retired
[boot-cycle page](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/newworld-boot/boot-cycle.md) has the stage-by-stage boot order
(Open Firmware → Trampoline → NanoKernel → 68k launch → Toolbox) with diagrams, from the 2026-06
LIGHT-default era.

**Start here**

- [`execution-layers.md`](execution-layers.md): the mental model (host → NanoKernel → blue task →
  68k emulator → Mac OS) and the HEAVY/LIGHT 68k launch selector.
- [`SUPPORTED-ROMS.md`](SUPPORTED-ROMS.md) and [`BOOT-PAIRING-MATRIX.md`](BOOT-PAIRING-MATRIX.md):
  which ROM and OS pairings are admitted and supported. Read before claiming "X boots".
- [`ADDRESS-CODEX.md`](ADDRESS-CODEX.md) (rendered from [`addresses.tsv`](addresses.tsv)): every
  special guest address, its meaning and the tool that reads it.

**Boot path and machine**

- [`OF-CI-FIDELITY.md`](OF-CI-FIDELITY.md), [`PACKED-DEVICE-TREE-FORMAT.md`](PACKED-DEVICE-TREE-FORMAT.md),
  [`GETSTARTUPDEVICE-BOOTPATH.md`](GETSTARTUPDEVICE-BOOTPATH.md): Open Firmware client interface,
  device tree and boot-device selection.
- [`nanokernel.md`](nanokernel.md), [`memory-map.md`](memory-map.md),
  [`CFM-MIXEDMODE-REFERENCE.md`](CFM-MIXEDMODE-REFERENCE.md): kernel contexts, KDP layout, and CFM /
  Mixed Mode lookup.
- [`BOOT-MEDIA-FORMATS.md`](BOOT-MEDIA-FORMATS.md): disc and disk containers and the guest ATA
  driver path.
- [`LOWMEM-ADDRESSING-GRAVEYARD.md`](LOWMEM-ADDRESSING-GRAVEYARD.md): binding before any change to
  how guest `[0, 0x4000)` is mapped.
- [`I3347-SAME-PID-RESTART.md`](I3347-SAME-PID-RESTART.md): in-place **Special → Restart**.
- Devices: [`USB-OHCI.md`](USB-OHCI.md), [`CUDA-RX-HANDSHAKE.md`](CUDA-RX-HANDSHAKE.md).

**NVRAM / PRAM**: start at [`NVRAM.md`](NVRAM.md), which lists every `NVRAM-*` page and its
status; [`CORE99-NVRAM-CONTRACT.md`](CORE99-NVRAM-CONTRACT.md) is the ROM-side client contract.

**Methods and recipes**

- [`BOOTSTATE-DIVERGENCE-PLAYBOOK.md`](BOOTSTATE-DIVERGENCE-PLAYBOOK.md),
  [`RING-ANALYSIS.md`](RING-ANALYSIS.md), [`GRADUATED-SELECTORS.md`](GRADUATED-SELECTORS.md).
- [`FINDER-BASELINE-RECIPE.md`](FINDER-BASELINE-RECIPE.md) and
  [`FINDER-VM-ON-RECIPE.md`](FINDER-VM-ON-RECIPE.md): historical v02.27 / 9.2.1 recipes that tools
  still parse. For the supported path, use `sheep boot --profile newworld-native-product-v0228`.

[`glossary-and-sources.md`](glossary-and-sources.md) defines the terms and lists the published
sources these pages rely on.
