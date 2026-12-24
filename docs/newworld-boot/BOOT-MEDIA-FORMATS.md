# Boot-media formats & the HEAVY disk-boot path

**Scope:** what on-disk formats the HEAVY (real-ROM NewWorld) boot path can and can't
boot, *why*, and the concrete bridges for the common cases we'll want later — booting
plain **HFS volumes**, and **auto-detecting / booting ISOs (CDs)**. Written 2026-07-22
([#314](https://github.com/khawkins98/NewSheep/issues/314)) after cracking `GetStartupDevice` (see
[`GETSTARTUPDEVICE-BOOTPATH.md`](GETSTARTUPDEVICE-BOOTPATH.md)) and discovering the boot
then correctly stalls because the *test disk isn't bootable*. Updated 2026-07-25
for [#365](https://github.com/khawkins98/NewSheep/issues/365)'s donor-free clean-room driver and live Finder acceptance.

---

## TL;DR — the compatibility matrix

| Media | `block0` sig | Driver partition | Bootable? | HEAVY `.ATALoad` boots it? | Why |
|---|---|---|---|---|---|
| **APM ATA hard disk** (real Mac HD) | `ER` (APM DDM) | `Apple_Driver_ATA` | yes (HFS has `LK`) | **✅ yes** — the target format | `.ATALoad` loads the ATA driver from the driver partition; drive registers; HFS partition has `LK` boot blocks + a System |
| APM ATA hard disk, **empty HFS** (our `q314` test disk) | `ER` | `Apple_Driver_ATA` | **no** (HFS is `untitled`, no `LK`) | ⚠️ registers the drive, but boot-block read finds no `LK` → boot-device loop spins | driver loads fine; the HFS volume just has no System |
| **Bare HFS, passed directly** (`macos922.dsk`, `macos86_fresh.dsk`, e2e boot disks) | `LK` (HFS boot blocks) | — (no APM) | yes | **❌ no** | no APM ⇒ no driver for `.ATALoad`; use `craft-bootable-ata-disk.py --hfs` |
| **Bare HFS, donor-free wrapper ([#365](https://github.com/khawkins98/NewSheep/issues/365))** | generated `ER` DDM/APM | generated clean-room `.ATADisk` | yes | **✅ yes** | the generated driver follows Device Manager/ATA Manager APIs and preserves the HFS bytes exactly |
| **ISO / Mac install CD** (`macos_921_ppc.iso`) | `ER` (APM CD!) | `Apple_Driver_ATAPI` (+`Apple_Driver43_CD`) | yes (`Macintosh HD` partition has `LK`) | **❌ no** (as an ATA disk) | it's APM+bootable, but its drivers are **ATAPI/CD**, not `Apple_Driver_ATA`; `.ATALoad` finds no ATA driver → no drive registers |

**Bottom line:** the ROM still boots one on-disk shape—an APM disk with an ATA
driver partition and a bootable `Apple_HFS`—but [#365](https://github.com/khawkins98/NewSheep/issues/365) can now generate that shape
from a bare-HFS image **or the HFS partition inside an APM Mac CD** without
copying a proprietary driver. A future ATAPI path would boot the CD natively;
today `sheep` performs that compatibility adaptation automatically.

The generated driver also follows StartLib's physical partition-map discovery contract. It leaves
the Apple-unsupported `'ofpt'` Driver Gestalt selector unsupported, answers packed `'boot'`, and
implements control code 17 as a synchronous switch between partition-relative and physical Prime
positions. StartLib enables physical mode only while reading the APM, then disables it. This keeps
ordinary volume I/O HFS-relative while allowing the ROM to derive the boot partition from disk.

## User-facing workflows

The normal entry point is now `SheepShaver/tools/sheep`; the lower-level
`craft-bootable-ata-disk.py` and `apm-tool` remain available for experiments.

```bash
# What is this file, which HFS partition would boot, and is it already ATA-ready?
SheepShaver/tools/sheep media inspect MacOS921.iso

# One boot, source-preserving. Accepts bare HFS, a Mac APM ISO/CD, or an ATA image.
SheepShaver/tools/sheep boot --profile heavy-finder --media MacOS921.iso

# Keep the derived ATA image instead. The boot volume is locked unless --writable is explicit.
SheepShaver/tools/sheep media wrap MacOS921.iso --output MacOS921-ata.dsk

# Create a sparse blank hardfile for Mac OS to initialise as a data volume.
SheepShaver/tools/sheep media create Scratch.hfv --size 256M

# Attach a blank, writable ATA device 1 while booting installer media.
# The target is deliberately passed through, not copied: guest formatting and
# installation changes persist in this file.
SheepShaver/tools/sheep boot --profile heavy-finder --media MacOS922.iso \
  --target Macintosh-HD.dsk
```

`boot --media` is non-destructive in both relevant senses:

1. the input is opened read-only and never changed; and
2. the generated HFS partition is marked locked by default, preserving the
   original-media signal Mac OS 9.2.1 checks.

For a bare HFS or non-ATA APM, `sheep` streams the HFS partition into a temporary
donor-free ATA container, passes that disposable file to the emulator, and removes
it after the slot boot exits. For an existing ATA image it makes a disposable
host-writable copy. This is deliberately described as a **transient wrapper**, not
a zero-copy emulator overlay: the current implementation writes a temporary
derived file. For an APM CD, the original ISO is also attached as the CD-ROM while
its HFS partition supplies the ATA boot wrapper.

`media create` does not pretend to format HFS. It creates an empty sparse hardfile
and leaves filesystem initialisation to Mac OS, which is the same ownership model
as the historical SheepShaver “Create Volume” UI.

`boot --target` exposes that sparse hardfile as ATA device 1. The target must already
exist, be writable, non-empty, and a multiple of 512 bytes; it is intentionally not
inspected as boot media because a fresh installer destination has no HFS/APM signature
yet. `--target` and a raw `NS_M18_ATA_SLAVE_IMAGE` override are mutually exclusive.

An explicit `--env NS_M18_ATA_IMAGE=IMAGE` is the lower-level form of the ATA device-0
contract, not a generic media attachment. `sheep boot` therefore requires that image to
contain `Apple_Driver_ATA`. It rejects a CD/ATAPI map, bare HFS, or unrecognized image
before launch: use `--media` to make a transient ATA wrapper, or `sheep media graft` to
make a persistent combined installer+target disk. Exact unsupported-transport research
can use `ss-slot-boot.sh` directly. This guard prevents [#463](https://github.com/khawkins98/NewSheep/issues/463)'s boot-device scan
livelock, where a map containing only CD/ATAPI drivers was attached as an ATA hard disk.

#### Installer-target status (verified 2026-07-30)

**VERIFIED:** `make e2e-newworld-native-install` creates a raw sparse 2 GiB target,
attaches the original 9.2.2 ISO read-only as the ATAPI master and the target as the ATA
slave, and boots the CD without a compatibility wrapper. The shared VNC/UIDUMP driver
opens Drive Setup, initializes the raw target, runs the standard installer, and then
boots the installed target as the ATA master with the ISO absent. The second boot must
independently report Mac OS 9.2.2 and a settled Finder before authentic guest shutdown.
The source ISO hash is checked before and after the journey.

Drive Setup writes the authentic target layout: an Apple partition map, two
`Apple_Driver_ATA` partitions, `Apple_Driver_IOKit`, `Apple_Patches`, and `Apple_HFS`.
The installed volume is HFS+, so the gate validates its APM layout and proves its content
by booting it; hfsutils sees only the small HFS compatibility wrapper and is not a valid
HFS+ installation inspector. A 512 MiB negative run filled the target and the installer
misreported the failure as a problem reading source file `Big System Morsels`; ATAPI
telemetry recorded zero backend errors. Keep at least the gate's 2 GiB default and treat
free-space preflight/warnings as a product requirement, not an optical-transport fix.

### SiliconSheep uses the same contract

SiliconSheep's **NewWorld** wizard is a GUI client of the source-media workflow, not another media
implementation. It accepts the same HFS/APM/ISO inputs, runs `sheep preflight` before launch,
and starts the `newworld-product` launch profile with the VM's prefs as a slot template.
Consequently the GUI and CLI share:

- asset resolution and actionable missing-asset remedies;
- media inspection and rejection of non-bootable/unrecognised input;
- the transient source-preserving locked ATA wrapper;
- the pinned profile gates, per-run provenance, and SIGTERM-aware teardown.

For a plain source-media VM, the manifest owns one immutable external source and each launch uses a
disposable copy/wrapper. Direct `disk`/`cdrom` prefs would attach another path alongside `--media`,
so SiliconSheep removes them from the slot template. Imported/legacy NewWorld prefs are migrated
once and backed up as `prefs.pre-newworld-migration`.

For a fresh install, the wizard attaches the qualified installer as native read-only ATAPI and
creates one standalone sparse `system.dsk` as the writable ATA target. After Setup and guest
shutdown, **Eject Installer CD…** (or **Actions → Finish Installation…**) offers
**Eject CD & Start Mac** to start the standalone system without the installer. SiliconSheep
commits the installed role only after guest-observed 9.2.2 and settled Finder. The
product's supported Restart is authentic Cuda RESET → same-PID in-process reset
(`#3360`, `#3411`; `NS_NEWWORLD_RESTART` and the older exit-75 supervisor relaunch
were retired in `#3507`).

These two storage roles are intentionally different. Only an immutable source-media VM offers
**Replace**. A persistent installer/installed VM labels its disk as writable VM-owned storage and
refuses generic source replacement, because its saved partition roles describe that exact disk.
Production SiliconSheep apps bundle the open-source `sheep` runtime/profile/media adapter; the
emulator and proprietary ROM/media remain separately installed or user-resolved inputs.

OldWorld VMs intentionally do **not** use this adapter. They retain direct SheepShaver prefs,
writable hardfiles, and an optional paravirtual CD. Existing NewWorld `combined.dsk` profiles remain
supported and `sheep media graft` remains an advanced compatibility tool, but new persistent-target
requests default to `native-separate-v1`; creating another combined profile requires the explicit
`legacy-combined-v1` topology.

---

## The three on-disk formats, concretely

Read any of these with `python3` + `struct` (512-byte sectors); the APM ones start
`block0[:2] == "ER"` (Driver Descriptor Map), then block 1.. is the Apple Partition Map
(`PM` signature per entry, `pmPartType` at +48, `pmPyPartStart`/`pmPartBlkCnt` at +8/+12).

1. **APM (Apple Partition Map) — the real Mac hard-disk / CD layout.**
   `ER` DDM at block 0, then a partition map, then partitions. A bootable Mac disk has:
   - `Apple_partition_map` (the map itself),
   - one or more **driver partitions** — `Apple_Driver_ATA` (hard disk) **or**
     `Apple_Driver_ATAPI`/`Apple_Driver43_CD` (CD) — these hold the *disk's own* device
     driver, which the ROM loads via `.ATALoad`,
   - `Apple_Patches` (ROM patch partition),
   - one or more `Apple_HFS` partitions — the volumes. The *bootable* one starts with
     `LK` boot blocks (logical block 0-1) followed by the HFS MDB (`BD`, block 2) and a
     blessed System Folder.
   - The **partition index matters**: `GetStartupDevice` matches the bootpath's `:N`
     against the DQE's materialized partition = the boot HFS partition's APM index (see
     the bootpath doc). On a standard Drive-Setup disk that's `#6`; on the 9.2.1 install
     CD it's `#9`. **This is disk-specific** — it must be discovered, not hardcoded.

2. **Bare HFS — no partition map at all.**
   `LK` boot blocks at *disk* block 0 (`block0[:2] == "LK"`), MDB at block 2, System
   after. This is a whole-disk HFS volume with no APM wrapper and no driver partition.
   Most of the project's convenience disks are this (they were made for the LIGHT path).

3. **ISO / Mac install CD — APM on CD media.**
   Mac install CDs are *APM-partitioned* (so they read exactly like a hard disk at
   512-byte granularity), bootable, but their driver partitions are **ATAPI/CD** drivers
   (`Apple_Driver_ATAPI`, `Apple_Driver43_CD`) because the real medium is a CD-ROM on the
   ATAPI bus, not an ATA hard disk. `macos_921_ppc.iso`: `ER` DDM, boot volume =
   `Apple_HFS "Macintosh HD"` at partition **#9** with `LK` boot blocks.

---

## Why the HEAVY path is picky, and where the pickiness lives

The HEAVY path uses the **real ROM `.ATALoad`** to bring up the disk: it reads the disk's
APM, finds a driver partition **matching the bus/device class** (ATA hard disk), loads
that driver (an LBA-64 ndrv), and registers a drive. Two hard requirements fall out:

- **An APM with a matching driver partition.** Bare-HFS has none. The ISO has ATAPI ones
  (wrong class for an ATA hard-disk presentation). Either way `.ATALoad` registers no
  drive, and everything downstream (`GetStartupDevice`, mount) never runs. *(Measured:
  ISO-as-ATA → `identify=1, sec_rd=14`, then dead-ends with `DrvQHdr.qHead=0`.)*
- **A bootable HFS partition** (`LK` boot blocks) — the ROM boot-device loop
  (`0x5000362c`) reads the boot blocks and only proceeds to the mount if it sees `LK`
  (`0x500039d6` `_Read` → `[buf]==0x4c4b`). Our `q314` test disk registers fine but its
  HFS is empty (`untitled`, no `LK`), so the loop *correctly* keeps looking.

The relevant code: `.ATALoad`/driver-load is ROM-driven; our side is the ATA device model
`SheepShaver/src/machine/dev_ata.cpp` (the transport) + `NS_M18_ATA_IMAGE` (the backing
image). The *byte-stream* disk-serve in `trampoline_ofci_backends.cpp` is a **separate**
backend (`disk_iso_path()`, for the OF read-blocks path) — do not conflate the two.

---

## Bridges & future work (the point of this doc)

### A. Boot a plain HFS volume (no APM / no driver partition)
The ROM's native KeyLargo ATA Manager does issue guest-owned AddBus on the accepted
APM path: [#316](https://github.com/khawkins98/NewSheep/issues/316) measures `NativeATAMgr` PB `v2/0x93` with the host scheduler deleted.
That does **not** establish bare-HFS support. The current successful trajectory still
loads `Apple_Driver_ATA` from the APM before the boot VCB appears. A plain-HFS image
starting `LK` is rejected by that Driver Descriptor Record check.

- Status: passing bare HFS directly remains unsupported, by design. `--hfs` now
  supplies the missing on-disk producer: a generated APM plus a clean-room driver.
  This is an image-authoring bridge, not an emulator-side synthetic DCE/DQE/VCB.

### A2. General APM authoring workflow — BUILT ([#325](https://github.com/khawkins98/NewSheep/issues/325)/[#365](https://github.com/khawkins98/NewSheep/issues/365))
Nearly every SheepShaver-era asset is **bare HFS** (classic SheepShaver's paravirtual driver
never needed APM), but the faithful HEAVY path requires real APM + driver partitions. The
workflow split cleanly: `apm-tool graft` adds writable data volumes ([#325](https://github.com/khawkins98/NewSheep/issues/325)), while
`craft-bootable-ata-disk.py --hfs` authors a boot disk with a source-built ATA driver
([#365](https://github.com/khawkins98/NewSheep/issues/365)). The boot wrapper remains **locked by default** for the `$76` original-media
gate. No `dev_ata` synthetic view was needed, so the guest still discovers every
DDM/APM/driver/DCE/DQE/VCB object from real disk bytes and guest code.

### A2a. `apm-tool` — the writable-data-volume path (landed, [#325](https://github.com/khawkins98/NewSheep/issues/325))

The A2 workflow resolved to a CLI: **`apm-tool`** (`SheepShaver/tools/apm-tool` + shared
library `apm.py`). Its `graft` verb adds a bare-HFS image as an additional **writable**
`Apple_HFS` partition on an APM disk you already boot from — **no proprietary driver
donor**. The donor-free finding: there is only one ATA device in the machine, so the new
volume has to live on the same disk, and the already-loaded `.ATADisk` driver scans the
partition map itself (per-partition write-protect via `pmPartStatus` bit 5); the `$76`
locked-media gate only checks the *boot* volume's `vcbAtrb`, so a grafted data partition
can be writable while the System partition stays locked — **live-confirmed** for DQE
registration ([#325](https://github.com/khawkins98/NewSheep/issues/325) acceptance, ×4 runs incl. settled Finder: the grafted partition registers
as a distinct writable drive — DQE drive 9, WP byte clear — alongside the locked boot DQE
drive 8). **But end-to-end auto-mount is a NEGATIVE as observed:** even at a settled Finder
desktop the grafted volume never gets a VCB (the drive registers, the volume doesn't mount).
Root-cause direction (expert advisory, confirming trap-handler probe pending): a **System-startup
drive-queue-sweep / `diskEvt` auto-mount gap** — a genuine faithfulness bug (real multi-partition
disks auto-mount all HFS volumes at boot), in the RAM-resident System startup code; **not** [#316](https://github.com/khawkins98/NewSheep/issues/316)
(AddBus is upstream and already produced the DQE) and **not** a tool defect (the graft sets the
correct `0x40000077` automount value). Full finding + disasm citations:
`docs/archive/2026-07/superpowers/specs/2026-07-23-apm-tool-design.md` §2. `info` lists partitions +
decoded status; `set-status` flips writable/locked on an existing partition in place.
Boot-disk authoring is `craft-bootable-ata-disk.py --hfs`; since [#365](https://github.com/khawkins98/NewSheep/issues/365) it no longer
needs an `Apple_Driver_ATA` donor.

**Usage** — end-to-end, add a writable data volume to your faithful-ATA boot disk. The
faithful path has a **single** ATA device, so the data volume lives on the *same* disk you
boot from (`graft` writes a new image; the input is untouched), and you point the emulator's
one ATA image at the result:

```bash
# 1. Inspect a disk (partition table + locked/writable + HFS volume names / LK / blessed):
SheepShaver/tools/apm-tool info myboot.dsk

# 2. Graft a bare-HFS image on as a writable data partition (any classic HFS .dsk/.img works):
SheepShaver/tools/apm-tool graft --disk myboot.dsk --hfs mydata.dsk --out boot+data.dsk --name Data
#    (--locked to graft read-only; --name STR to set the volume/partition name;
#     --force to overwrite an existing --out, e.g. when re-running the graft)

# 3. Boot the faithful ATA path against the grafted disk (HEAVY NewWorld boot):
SheepShaver/tools/ss-slot-boot.sh --profile heavy-finder \
    --env 'NS_M18_ATA_IMAGE=/abs/path/boot+data.dsk'

# Flip a partition's write-protect later, in place:
SheepShaver/tools/apm-tool set-status boot+data.dsk --part N --writable   # or --locked
```

Full walkthrough (prerequisites, disk crafting, gate-by-gate breakdown, known limitations):
[`HEAVY-BOOT-GUIDE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/HEAVY-BOOT-GUIDE.md).

### B. Boot / auto-detect an ISO (CD)
Two sub-cases, and detection is easy (read `block0`):
- **Detection:** `block0[:2] == "ER"` → APM (hard disk *or* CD — look at the driver
  partition types: `Apple_Driver_ATA` ⇒ treat as ATA disk; `Apple_Driver_ATAPI`/
  `Apple_Driver43_CD` ⇒ it's a CD image); `block0[:2] == "LK"` → bare HFS; ISO-9660 PVD
  at offset `0x8000` (`CD001`) also flags a CD. A small `probe_media_format()` helper in
  the disk backend can classify and route.
- **Booting a CD** properly needs the **ATAPI/CD device + driver path**, not the ATA
  hard-disk `.ATALoad`. That's a distinct device model (ATAPI packet commands, 2048-byte
  logical blocks) and a distinct driver partition class. It's a real work item, but the
  APM/partition-walking + `GetStartupDevice` matching machinery we just built is reused —
  only the transport and the driver-partition class differ. (The bootpath terminal for a
  CD would be `cdrom`/`atapi-disk`, not `ata-disk` — same three-gate logic, different
  node name; see the bootpath doc.)
- **Implemented compatibility path ([#365](https://github.com/khawkins98/NewSheep/issues/365) follow-up):** the ISO already *contains* a bootable
  `Apple_HFS` (partition #9 on the measured 9.2.1 image). `sheep boot --media IMAGE.iso`
  discovers that partition, streams it into the donor-free APM **ATA** wrapper, keeps the
  partition locked, and attaches the original ISO as CD media. `sheep media wrap` persists
  the same derived ATA image. No proprietary driver bytes and no source mutation are involved.

Real Macs boot the 9.2.1/9.2.2 CDs through their ATAPI/CD drivers, and NewSheep's shared native
controller now does the same for the verified 9.2.2 lifecycle below. The ATA wrapper remains a
separate compatibility/product workflow. System 9.2.1's `$76` startup check expects
original/read-only media semantics; the wrapper preserves those through the locked APM
partition-status bit. Transport choice and locked-media policy remain different constraints.

#### Native ATAPI census (QEMU behavioral oracle, 2026-07-28)

**VERIFIED:** a fresh canonical QEMU mac99 run (9.0.1 ROM swap on the 9.2.1 CD) records
guest-issued ATAPI packets. The observed command set is `TEST UNIT READY` (`0x00`),
`START STOP UNIT` (`0x1b`), `READ CAPACITY(10)` (`0x25`), `PREVENT/ALLOW MEDIUM REMOVAL`
(`0x1e`), `REQUEST SENSE` (`0x03`), `READ(10)` (`0x28`), and `READ(12)` (`0xa8`). The
read packets use 2,048-byte CD logical blocks. `READ(12)` dominates the captured boot
traffic and QEMU reports both PIO and DMA transfers; a primary ATAPI model that implements
only `PACKET` plus a 512-byte PIO read is therefore insufficient.

The same capture records the IDE taskfile contract: the CD is probed with `IDENTIFY PACKET`
(`0xa1`) and receives `PACKET` (`0xa0`) for the 12-byte SCSI CDB. Its first returned identify
word is `0x85c0`; the full 256-word record is reproducible through `ide_data_readw`, rather than
being synthesized from a generic ATAPI template. PIO packet phases request the 2,048-byte window
through Cylinder Low/High (`0x0800`); DMA phases require the KeyLargo DBDMA channel. These are
observed behavioral values, not QEMU MMIO-address values.

The reproducible QEMU event set is
[`atapi-trace-events.txt`](../../SheepShaver/tools/qemu_oracle/atapi-trace-events.txt):

```bash
cd SheepShaver
./tools/qemu-rig.sh --rundir /tmp/qemu-atapi-census --timeout 45 --ladder '' \
  --trace "$PWD/tools/atapi-trace-events.txt" --quit --no-vnc
```

**IMPLEMENTATION BOUNDARY:** `dev_dbdma` has a callback-bound, unit-tested descriptor
foundation, but the verified 9.2.2 native-CD lifecycle completes over the controller's PIO packet
path; it does not prove native ATAPI DMA. Branch, wait, interrupt, and non-stream descriptor
controls remain intentionally unsupported until their real descriptor traffic is captured. Do
not call the ATA wrapper native ATAPI, and do not generalize this PIO result into a DMA claim.

`dev_atapi` supplies the corresponding packet/data core for this census: the observed commands
above, fixed-format sense, big-endian capacity, and 2,048-byte `READ(10)`/`READ(12)` block
streaming are unit-tested against an injected read-only CD backend. `dev_ata` now also routes an
explicitly bound master through measured `IDENTIFY PACKET`/`PACKET` PIO phases; its 12-byte CDB
and identify response are controller-tested. `NS_M18_ATAPI_IMAGE` binds a 2,048-byte-aligned ISO
read-only at device 0. The committed `newworld-native-atapi-922` profile and
`make e2e-newworld-native-install` select it explicitly. The build dependency covers the shared
ATAPI layout, preventing stale ATA/MMIO consumers from interpreting shifted fields.

**BIN/CUE boundary ([#890](https://github.com/khawkins98/NewSheep/issues/890)):** NewSheep has no BIN/CUE implementation. The old Unix/Windows
`--with-bincue` switch selected a missing `bincue.cpp`, and the legacy Xcode projects referenced
missing BIN/CUE sources (including the removed BasiliskII tree), so those stale build surfaces
were removed. The shared dormant
interface is not a supported backend. Any separately approved restoration must start with
half-open track-boundary, independent audio/data cursor, negative-path, and mixed-track tests;
[PocketShaver pull request 30](https://github.com/carbjo/PocketShaver/pull/30) is a GPL-2.0-or-later scenario lead, not code imported by this decision.

#### First native-master run (2026-07-28)

**VERIFIED:** with the original `macos-922-uni.iso` bound through `NS_M18_ATAPI_IMAGE` at device
0 and `macos922-install-target.dsk` at ATA device 1, the authentic `newworld-e2e-v0228` run opened
both backends. Initially it issued `0xec` on master and then followed the ATA path, with zero
`0xa1`/`0xa0` commands. QEMU's device-0 probe readback is `Sector Count/Sector Number=01/01` and
`Cylinder Low/High=14/eb`; after matching that verified ATAPI signature, the same run issued
repeated `0xa1` followed by `0xa0` and completed seven all-zero `TEST UNIT READY` CDBs. Matching
the QEMU packet status (`0x58`, including `DSC`) increased the observed packet count from three to
seven. It still made no CD data transfer and no target write.

**FINAL VERIFIED BOUNDARY (2026-07-30, [#464](https://github.com/khawkins98/NewSheep/issues/464)):** the integrated shared taskfile publishes the
packet device's interrupt reason, status, error, and the **actual length of each DRQ data phase**.
The host-programmed maximum remains separate so multi-phase reads retain their limit. QEMU's
same-ROM oracle reports the same exact reply sizes (8/18/36/2,048/4,096 bytes). Publishing the
host maximum for short replies made the guest overread inquiry/sense/capacity data; the later
`_SysError` was only the sink. With the actual phase length published, the native ISO reaches
Finder, Drive Setup initializes the separate raw target, the standard installer completes, and
the installed target boots to 9.2.2 Finder with the ISO absent.

**SUPERSEDED NEGATIVE CHECKPOINT:** the non-zero words of the 256-word IDENTIFY PACKET record matched the
captured QEMU response, and the model also reproduces the `0x50→0x00` ATAPI status transition
after the observed `55/aa, aa/55, 55/aa` presence probe. The authentic run still loops between
`0xa1` and a zero `TEST UNIT READY` CDB (115 ATA commands / 57 packets in 25 seconds), with no
`START STOP`, capacity, CD read, or target write. These changes therefore make the next packet
phase/interrupt-reason investigation narrower; they were not an installation-progress claim.

**SUPERSEDED TOPOLOGY CHECKPOINT:** per-device taskfile signatures are isolated: selecting ATA device 1
after the ATAPI master reports the ATA `01/01, 00/00` signature rather than leaking the CD's
`01/01, 14/eb` signature. That prevents a false `IDENTIFY PACKET` command to the installer target.
The earlier run then chose only the target path, but current integrated-controller evidence refutes
that as a standing constraint. With both devices attached the CD follows the same 157-packet,
412-block trajectory as CD-only, while the target is identified and reads 9 sectors with zero writes;
the disposable target remains byte-identical. The later actual-phase-length repair clears that
System Error sink. Target visibility does not suppress ATAPI; the dedicated lifecycle gate now
proves initialization, installation, and ISO-free target boot.

### C. Dynamic partition selection (needed for *any* of the above)
`GetStartupDevice` requires the bootpath `:N` to equal the boot HFS partition's APM index
(disk-specific: `#6` on the Drive-Setup disk, `#9` on the ISO). Today it's set by
`NS_M18_OFCI_BOOTPATH` (hardcoded per profile). The robust version scans the ATA image's
APM for the first (or blessed) `Apple_HFS` partition and emits `:N` for it. The scan is a
few `Apple_Partition_Map` reads; the wrinkle is that the OF-CI must read the *ATA* image
(`NS_M18_ATA_IMAGE`), which the current `tramp_ofci_disk_read_sectors` does **not** (it
reads `disk_iso_path()`), so a small ATA-image read hook is owed. Tracked as the
"dynamic-partition TODO" in the `BOOTPATH_DISK` comment.

---

## The driver-partition contract ([#365](https://github.com/khawkins98/NewSheep/issues/365) research)

**What `.ATALoad` requires of a disk in order to accept its driver.** Measured 2026-07-25 against the
working 9.2.1 boot disk; every claim below is backed by a boot. This is the enabling knowledge for
[#365](https://github.com/khawkins98/NewSheep/issues/365) (ship our own driver so a bare HFS image boots), and it is deliberately **container structure
only** — documented APM / Device Manager territory, not Apple's driver logic.

### 1. Block 0 — the Driver Descriptor Record

`sbSig` `'ER'`, `sbBlkSize`, `sbBlkCount`, `sbDrvrCount`, then 8 bytes per driver:
`ddBlock` (4) · `ddSize` (2, in blocks) · `ddType` (2). On the working disk:

| | `ddBlock` | `ddSize` | `ddType` |
|---|---|---|---|
| driver[0] — loader | 64 | 21 blocks (10,752 B) | `0x0701` |
| driver[1] — `.ATADisk` | 118 | 34 blocks (17,408 B) | `0xf8ff` |

### 2. Both drivers are required

Rebuilding the DDM to declare **only** `.ATADisk`, with driver[0] zeroed → **boot FAILS**. A
synthetic disk must supply both roles, not just the block driver.

### 3. `Apple_Driver_IOKit` and `Apple_Patches` are NOT required

Neither appears in the DDM. Zeroing both — 1024 of the 1216 prefix blocks — still boots to `[READY]`
in 78.8 s. **So the minimum prefix is 192 blocks (96 KB)**, not the 608 KB archived in [#359](https://github.com/khawkins98/NewSheep/issues/359). (The
larger artifact is kept anyway; the extra 512 KB costs nothing and preserves the option of a
different cut point.)

### 4. The ROM validates the driver image — `pmBootCksum`

The partition-map entry carries `pmBootSize` (== `ddSize` × 512), `pmProcessor` = `'68000'`, and a
16-bit `pmBootCksum`. The algorithm is **add each byte, then rotate the accumulator left**:

```python
s = 0
for b in partition_image[0:pmBootSize]:
    s = (s + b) & 0xFFFF
    s = ((s << 1) | (s >> 15)) & 0xFFFF     # rotate left 1
```

⚠ **The operand order matters.** Rotate-then-add reproduces neither real value; it was the first
guess and it was wrong. A test pins the distinction (`test_apm_driver.py`).

Reproduces Apple's values exactly: `0xe4ee` (loader) and `0xca71` (`.ATADisk`). Verified **causally**,
not by coincidence:

| variant | verdict |
|---|---|
| flip one byte inside the loaded image (in its padding) | **FAIL** |
| same flip, `pmBootCksum` recomputed | **PASS** — `[READY]` 102.3 s |

This also dissolves the "install-time trailer" puzzle from [#359](https://github.com/khawkins98/NewSheep/issues/359) above: the 209 bytes past the driver
body are simply the tail of the image the ROM loads (inside `ddSize`), and breaking them broke the
checksum. The earlier hypothesis that they encoded machine-specific absolute addresses is
**withdrawn** — it was never tested and this explanation fits the evidence.

### 5. We can already generate the whole container

`SheepShaver/tools/core/apm.py` implements it: `boot_cksum()`, `parse_drivers()`, `set_drivers()`,
`driver_boot_fields()`, `set_driver_boot_fields()`. Two levels of proof:

- **Byte-identical round-trip:** regenerating block 0 and both driver map entries from our own code
  reproduces Apple's bytes exactly (`test_apm_driver.py`, runs where the disk exists).
- **Live:** a disk with block 0 and both entries' boot fields **wiped and rebuilt by `apm.py`** boots
  to `[READY]` in 79.7 s, with the guest-side `.ATALoad`/ATA chain intact.

**Consequence for [#365](https://github.com/khawkins98/NewSheep/issues/365):** everything the ROM needs in order to *find and accept* a driver is
generated code with tests. The driver described below closes the remaining implementation gap.

---

## Donor-free ATA driver and crafting ([#365](https://github.com/khawkins98/NewSheep/issues/365))

The primary command is:

```bash
SheepShaver/tools/core/craft-bootable-ata-disk.py \
  --hfs /path/to/bootable-bare-hfs.dsk \
  --out /path/to/bootable-apm-ata.dsk
```

It creates one first-driver descriptor (`ddType=0x0701`), an
`Apple_Driver_ATA` partition containing NewSheep's pointer-based 68k
`.ATADisk`, and an `Apple_HFS` partition containing the input bytes
unchanged. The output is deterministic and locked by default.

The driver source is `SheepShaver/tools/ata-driver/atadisk.s`. GNU m68k
binutils assembles it to 2,686 bytes (SHA-256
`ada326bfe1ff871c6a3fb1fdf8342068a8e320816cf79444a13151f60c96bec8`);
the partition pads that to six sectors. `ata_driver.py` embeds the exact
payload so end-user crafting needs only Python's standard library, while
the CI source-equality gate prevents the embedded artifact drifting from
the assembly.

The driver follows the published Device Manager and ATA Manager contracts:
it scans the APM through `ATA_ExecIO`, installs its DCE with the published
Driver Gestalt capability bit, registers with ATA
Manager, and publishes up to four HFS partitions as distinct static DQEs through
`_AddDrive` plus normal `diskEvt`. Prime/Control/Status select the requesting
drive's partition start, size, write-protect status, and map index, and synchronous
Prime requests use real ATA commands. Device Manager reads
can exceed the ATA task-file sector-count byte; the Mac OS 9.2.1 loader asks
for `0x2d000` bytes (360 sectors), so Prime divides a request into at most
255-sector commands and accumulates `ioActCount` and `dCtlPosition`.

Live acceptance used a 639 MiB Mac OS 9.2.1 bare-HFS image and
`heavy-ata-aim-addbus`. The synthetic disk produced the authentic
`IDENTIFY -> INITIALIZE DEVICE PARAMETERS -> READ` order, a guest-created
drive-8/refnum--54 `'BD'` boot VCB, balanced ATA raises/lowers
(34,171/34,171), `[SYSV] osVersion=0x0921`, and Finder `[READY]` at 75.6 s.
The wrapper passed all 11 profile assertions. No emulator disk/DCE/DQE/VCB
or result synthesis was enabled.

Clean-room provenance is strict: implementation inputs were Apple's
published Device Manager, ATA Device Software Guide, TN1098, and TN1189,
plus in-tree GPL disk-driver behavior. The proprietary driver donor was
used only as a black-box positive boot control. Its code, constants,
layout, and control flow were not inspected or used.

---

## Historical driver-donor path ([#359](https://github.com/khawkins98/NewSheep/issues/359))

**You do not need this to craft or boot.** The donor remains a declared optional
historical asset solely to reproduce the original raw-splice experiment.

### What the donor must contain

The first **1216 blocks** of an APM disk that Drive Setup formatted as **ATA** (not ATAPI):

| # | type | start | blocks |
|---|---|---|---|
| 0 | DDM (block 0) | 0 | 1 |
| 1 | `Apple_partition_map` | 1 | 63 |
| 2 | **`Apple_Driver_ATA`** (loader) | 64 | 54 |
| 3 | **`Apple_Driver_ATA`** (`.ATADisk`, v3.2.8) | 118 | 74 |
| 4 | `Apple_Driver_IOKit` | 192 | 512 |
| 5 | `Apple_Patches` | 704 | 512 |

`craft-bootable-ata-disk.py` requires at least one `Apple_Driver_ATA` partition and an `Apple_HFS`
slot to overwrite; it copies blocks `0..hfs_start-1` verbatim, then patches the DDM's `sbBlkCount`
and the HFS partition-map entry.

### The procedure (⚠ NOT yet verified end-to-end)

Recorded from how the existing donor was produced. Nobody has re-run it since, so treat it as a
starting point and **update this section the first time someone does**:

1. Create a blank raw image (the existing donor is 128 MiB / 262144 blocks).
2. Boot a Mac OS install CD in QEMU `mac99` with that image attached as an **ATA/IDE** disk — it must
   present as ATA, not ATAPI, or Drive Setup writes `Apple_Driver_ATAPI` and the ROM's `.ATALoad`
   finds no ATA driver. `SheepShaver/tools/qemu_oracle/qemu-rig.sh` is the starting point for the QEMU side.
3. Run **Drive Setup** (ships on the install CD; the existing donor came from 8.1.x) and initialise
   the disk. This is the step that writes the driver partitions.
4. Verify with `SheepShaver/tools/apm-tool info <image>`: two `Apple_Driver_ATA` partitions, the first
   `Apple_HFS` at block 1216.
5. Take the prefix and record its identity:
   ```bash
   dd if=<image> of=driver-donor-ata-prefix.raw bs=512 count=1216
   md5 driver-donor-ata-prefix.raw     # record it in assets.toml
   ```
6. Prove it: craft a disk from it and boot.
   ```bash
   SheepShaver/tools/core/craft-bootable-ata-disk.py \
       --driver-donor driver-donor-ata-prefix.raw \
       --hfs-donor "<9.2.1 ISO>" --out /tmp/test.dsk
   SheepShaver/tools/sheep boot --profile heavy-finder --env 'NS_M18_ATA_IMAGE=/tmp/test.dsk'
   # expect: [READY] desktop settled ... BOOT-VERDICT: PASS
   ```

### Historical ISO extraction experiment — result retained, interpretation corrected

The attractive shortcut is the [#357](https://github.com/khawkins98/NewSheep/issues/357) move: pull the driver out of media the user already owns. **It
does not work, and this is a controlled result rather than an inference (2026-07-25, [#359](https://github.com/khawkins98/NewSheep/issues/359)).**

The ISO *does* contain the driver code — Drive Setup 8.1.x with ATA driver **3.2.8**, the same version
the donor carries, at ISO offsets `0x10da286b` (`.ATADisk`) and `0x10da6b43` (loader). The
`.ATADisk` body is **98.8% byte-identical** to the donor's. But:

```
0x0000..0x429e   17,055 B   driver body     <- byte-identical to the ISO
0x0018                1 B   flag            <- donor 0x44, ISO 0x00
0x429f..0x436f      209 B   trailer         <- NOT in the ISO. 22 nonzero bytes. LOAD-BEARING.
0x4370..         ~29 KB     zero padding
```

Five `heavy-finder` boots settled it:

| variant | verdict |
|---|---|
| unmodified donor-crafted disk (positive control) | **PASS**, `[READY]` 79.8 s, 69,296 log lines |
| `.ATADisk` partition zeroed (negative control) | FAIL, stall @ 20 s pre-System, 601 lines |
| both drivers from **pure ISO bytes** | FAIL, 490 lines |
| same, re-run **alone** (concurrency ruled out) | FAIL, 492 lines |
| **working donor driver, 209-byte trailer zeroed** | **FAIL**, 600 lines |

The last row proved that changing checksum-covered loaded bytes without updating
`pmBootCksum` breaks loader acceptance. It did **not** prove that those bytes were
install-time state or that their values were semantically executed.

The trailer is two 32-byte records:

```
0x429f  00 00 f2 78 40 00 00 00 00 00 00 38 c0 00 f6 fc 80 ... dc 64 d0
0x434f  00 00 f2 7a 30 00 00 00 00 00 00 38 10 00 f6 fc 80 ... dd 78 10
```

The former hypothesis that those fields were load-bearing install-time absolute
addresses is **WITHDRAWN**. [#365](https://github.com/khawkins98/NewSheep/issues/365) isolated the actual container rule:
`pmBootCksum` covers the complete `pmBootSize`, including this region; a one-byte
change passes when the checksum is recomputed. The clean-room driver neither copies
nor interprets these bytes.

---

## Historical raw-splice assets and command

Assets (`/Users/Shared/macemu/`): bootable disks are all **bare-HFS** (`macos922.dsk`,
`macos9_fresh.dsk`, `macos-8-6.dsk`, the `e2e-*-boot.dsk`); the **APM ATA** driver source is
`driver-donor-ata-prefix.raw` (has `Apple_Driver_ATA`, no HFS content — see below); the 9.2.1 **ISO**
is APM but CD/ATAPI. This describes the pre-[#365](https://github.com/khawkins98/NewSheep/issues/365) experiment, not current prerequisites.

> **The driver donor is now a declared, durable asset ([#359](https://github.com/khawkins98/NewSheep/issues/359), 2026-07-25).** It used to exist ONLY as
> `/tmp/q314-drive-setup-ata-ro-20260722.raw` — under the directory macOS purges — with no recorded
> way to regenerate it. Since the crafted boot disk is durable, losing it would not have broken
> today's boots; it would have made it impossible to craft *another* one, i.e. impossible for anyone
> else to reproduce the milestone from scratch. Now:
>
> | artifact | size | md5 | role |
> |---|---|---|---|
> | `driver-donor-ata-prefix.raw` | 622,592 B | `64d9cc38b32922f8a0caa390c957e0a3` | **the declared asset** — exactly what the splicer consumes |
> | `q314-drive-setup-ata-donor-20260722.raw` | 134,217,728 B | `af8e5b4c5315ae77b826e5b9b6363a8f` | the full original, kept belt-and-braces |
>
> Both are `chmod 444` and declared in `SheepShaver/tools/assets.toml` as `driver-donor-ata`
> (`optional` and historical — neither current crafting nor boot needs it), so
> `sheep doctor` may report it informationally.
>
> **Why 608 KiB and not 128 MiB:** `craft-bootable-ata-disk.py` reads only blocks
> `0..hfs_start-1` (1216 blocks) and discards the rest — the remaining 127.4 MiB is the donor's own
> scratch HFS volume, which the splice overwrites. **Verified:** a disk crafted from the 608 KiB
> prefix alone boots to `[READY] desktop settled` (79.0 s, `BOOT-VERDICT: PASS`).

**Historical compatibility (s418, 2026-07-22):** `craft-bootable-ata-disk.py` can still craft
one by raw-splice — it takes the `q314` disk's blocks up to its first `Apple_HFS` slot
verbatim (DDM + partition map + `Apple_Driver_ATA` partitions the loader already accepts),
splices a bootable-HFS donor's `Apple_HFS` in at that same start block, and fixes the
partition-map entry + DDM. HFS is partition-relative internally, so the `'LK'` boot blocks +
blessed System Folder survive the move. The boot partition stays #6, so `:6` still matches.

```bash
python3 SheepShaver/tools/core/craft-bootable-ata-disk.py \
  --driver-donor /Users/Shared/macemu/driver-donor-ata-prefix.raw \
  --hfs-donor "/Users/Shared/macemu/Apple Mac OS 9.2.1/macos_921_ppc.iso" \
  --out /Users/Shared/macemu/q314-bootable-ata.dsk
# NOTE (s426, #317): the HFS partition is authored LOCKED by default (pmPartStatus bit5
# clear) — required, because the CD-sourced 9.2.1 System's $76 "original media" gate
# bombs on a writable boot volume (SYSTEM-BOOT-GATES.md Gate 3). --writable exists only
# for HFS donors whose System lacks 'xboo'. Pre-built canonical asset:
# /Users/Shared/macemu/q314-bootable-ata-locked-20260723.dsk
cp .../q314-bootable-ata.dsk /tmp/boot.dsk   # per-run copy (slot hygiene; guest never writes)
SheepShaver/tools/ss-slot-boot.sh --profile heavy-ata-aim-addbus \
  --env 'NS_M18_ATA_IMAGE=/tmp/boot.dsk'
```

**Historical result:** this disk crossed the mount and later work reached Finder. The
then-current `0x50004d5e` interpretation is superseded by `ADDRESS-CODEX.md`: it was a
SysError dialog sink, not a VBL root. (The output disk holds a proprietary System — NOT
committable; only the tool is.) The QEMU-install route
(installing 9.2.1 onto the `q314` HFS via the rig that authored it) also works and is more
faithful, but is interactive/heavier.

---

## Cross-references
- [`GETSTARTUPDEVICE-BOOTPATH.md`](GETSTARTUPDEVICE-BOOTPATH.md) — the `ata-disk@0:6`
  bootpath format + the StartLib three-gate matcher (why the terminal, `@0`, and `:N`).
- `docs/dev/HANDOFF.md` — AIM/AddBus (native ATA driver) status; the live frontier.
- `docs/planning/newsheep/` — the `#194` disk-substrate program (Drive Queue, `_MountVol`,
  partition/mount plumbing).
- `SheepShaver/src/machine/dev_ata.cpp` — the ATA transport model.
- `SheepShaver/src/machine/trampoline_ofci_backends.cpp` — the OF byte-stream disk-serve
  (`disk_iso_path()`), distinct from the ATA image.
