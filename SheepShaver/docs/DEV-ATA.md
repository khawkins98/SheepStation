# dev_ata — native polled-PIO IDE/ATA MMIO transport (machine layer)

Machine-layer model for the disk-mount → System-load milestone ([#101](https://github.com/khawkins98/NewSheep/issues/101) successor, Plate 2).
Files: `src/machine/dev_ata.cpp`, `src/include/dev_ata.h`, `src/machine/test_dev_ata.cpp`.
It is ratified “hardware beneath the sequence,” alongside VIA, Cuda, OpenPIC, and SCC models.

## Why it exists

`dev_ata` backs the OF-CI `.../ata-3@20000/disk@1` node so the ROM's pre-ndrv 68k ATA Manager
mounts a real volume. It was introduced to break a CFM/`$ABE9` circularity: without a mounted disk
the System-RAM connect issuer never published NameRegistryLib, `$ABE9` stayed a stub, and boot
parked at `0x68067ed4` (historical; that wall is closed).

**FORGE LINE (hard):** this transport never host-writes NR/CFM/`[0x1da4]`. It serves real
blocks from a real HFS image; the guest's own DeviceMgr/FileMgr does the mount.

## Aperture and register map (T0-1, MEASURED)

- **Aperture (OURS):** `0xF3020000` = mac-io `0xF3000000` + `0x20000`, span `0x200`.
  **Rule 0:** QEMU T0-1's `0x80020000` is not this Core99 mac-io BAR.
- **IDE taskfile (regnum × 0x10):** `+0x00` Data (16-bit PIO FIFO), `+0x10` Error(rd)/
  Features(wr), `+0x20` SectorCount, `+0x30` LBA-low, `+0x40` LBA-mid, `+0x50` LBA-high,
  `+0x60` Device/Head (drive-select + LBA-mode bit `0x40`), `+0x70` Status(rd)/Command(wr),
  `+0x160` AltStatus(rd)/DevControl(wr). Data port 16/32-bit; taskfile registers 8-bit.
- **Protocol:** ATA disk paths use polled PIO (no ATA data DMA). Command setup is synchronous, and
  the model asserts the real level-held IDE INTRQ (`0x0d` for the modeled channel). Reading Status
  acknowledges the device line; AltStatus does not. IDENTIFY/READ assert when data is ready, WRITE
  asserts as each sector drain completes, and non-data command/error completion asserts normally.
  Reset and software-reset idle status is `DRDY|DSC = 0x50`; disassembly
  and the live KeyLargo AIM probe pin its presence test as `(AltStatus & 0x51) == 0x50`.
- **ATAPI Multiword DMA (`#2524`, default ON):** When the embedded ATAPI optical unit is wired and
  `NS_M18_ATAPI_DMA` is unset or `"1"`, the ATAPI device advertises Multiword DMA modes 0–2
  and transfers packet data through the Core99 DBDMA channel (`AtaAtapiDmaRead` / `dev_dbdma` in
  `dev_ata.cpp`). `NS_M18_ATAPI_DMA=0` opts ATAPI back to PIO-only, and any other non-empty
  value is refused (`[ATAPI-DMA] REFUSED ...; PIO only`) and falls back to PIO-only; the ATA
  disk transport itself remains polled PIO regardless.

## Commands

- **IDENTIFY DEVICE `0xEC`** — returns a 256-word block: general config `0x0040`
  (non-removable ATA), fabricated CHS geometry, serial/firmware/model strings (model =
  "SHEEPSHAVER NATIVE ATA DISK"), word 49 bit 9 = LBA supported, words 60/61 = total
  user-addressable LBA28 sector count derived from the backend size.
- **INITIALIZE DEVICE PARAMETERS `0x91`** — latches legacy CHS heads from
  `Device/Head[3:0] + 1` and sectors-per-track from SectorCount, returns `DRDY|DSC`, and
  raises the normal completion IRQ. LBA transfers are unaffected.
- **SET FEATURES `0xEF`** — implements only the same-driver, same-ROM QEMU-bounded feature classes:
  set transfer mode `0x03` when SectorCount selects the model's advertised default PIO mode `0x08`,
  enable read lookahead `0xAA`, and enable write cache `0x02`. Unsupported probes including `0x88` and
  `0x99` return `DRDY|ERR` plus ABRT, matching the oracle; unadvertised transfer modes are not accepted.
- **READ SECTORS `0x20`** — resolves either LBA28 or legacy CHS using the active `0x91`
  geometry (`((cylinder * heads) + head) * sectors + sector - 1`), latches SectorCount
  (0 → 256), sets DRQ, streams 512-byte sectors through the Data port, advances linearly,
  and clears DRQ when the last sector is drained.
- **WRITE SECTORS `0x30`** — the mirror drain path; guarded read-only (aborts with ERR/ABRT
  if the backend is read-only or the image opened O_RDONLY).
- Unsupported commands, out-of-range sectors, and invalid/uninitialized CHS geometry abort
  per spec (Status ERR, Error ABRT). Software reset via DevControl `SRST` re-arms the ATA
  reset signature.

## HONEST CAVEAT (Rule 0)

T0-1 used OpenBIOS, not the Mac ROM ATA Manager, so its MMIO address does not transfer by Rule 0.
The backed Sheep run uses real 9.0.1 KeyLargo AIM on an authentic no-host-AddBus/no-DT_BLOB path.
The [#316](https://github.com/khawkins98/NewSheep/issues/316) observer sees `NativeATAMgr` `v2/0x93`, then `EC@1 > 91@2 > 20@3`; the guest reads the
APM metadata, loads the LBA-64 driver, assigns BootDrive 8, creates a real drive-queue entry and
`'BD'` VCB, and reaches Finder. Host scheduler and [#350](https://github.com/khawkins98/NewSheep/issues/350) notification HLE are off.

This is a disk-mount crossing for the crafted bootable APM image. It is not evidence that
bare-HFS media boot without `Apple_Driver_ATA`, and it does not provide the guest-owned
sibling-volume notification needed to retire [#350](https://github.com/khawkins98/NewSheep/issues/350). The Data-port
endian boundary, `0x91`, CHS formula, and physical external-interrupt vector contract are
independently bounded by QEMU and ATA/ROM contracts; no QEMU code was copied. Multi-sector
CHS advances the internal linear address, but visible taskfile CHS advancement is not modeled.

## Backend

`AtaBackend` supplies `read_sector`, `write_sector`, `total_sectors`, and `read_only`; tests use
an in-memory buffer. Production caches a raw fd and uses `pread`/`pwrite`, with no stdio or bus-path
allocation. This deliberate §2g divergence lets synchronous PIO fetch on Command write under the
owning MMIO lock, modeling PIO latency.

## Gating / wiring status

The default-off gate registers the transport on `mmio_bus` at `ATA_CORE99_BASE`:

- `NS_M18_DEV_ATA=1` — register `dev_ata` on the bus at `ATA_CORE99_BASE`.
- `NS_M18_ATA_IMAGE=/path/to.raw` — back it with an Apple-partitioned raw disk image (no user-disk default;
  without it the device is present with no medium).

`NS_M18_DISK_BOOTDEV=1` exposes disk boot; `NS_M18_DISK_SERVE=1` enables the diagnostic
read-blocks backend. `heavy-ata-aim-addbus` combines them with read-only AddBus/order/VCB checks.
Gate-off boots are unchanged.

## Test

`make test_dev_ata` (from `src/machine/`) is standalone; `make -C src/machine test` runs the full
machine suite. `test_dev_ata.cpp` contains 547 `CHECK(...)` assertions and 4 `assert(...)` checks
pinning reset/presence, IDENTIFY, LBA and CHS reads/writes, status transitions, IRQ/Status
acknowledgment, aborts, software reset, and count-0-means-256. Multi-sector CHS advances the
internal linear address; visible taskfile advancement remains unmodeled. Companion ATAPI and
ATAPI-DBDMA unit targets in `src/machine/Makefile` (`test_dev_atapi`: 187 `CHECK` + 4 `assert`;
`test_dev_atapi_dma`: 54 `CHECK`; `test_dev_ata_dbdma_bridge`: 13 `CHECK` + 1 `assert`) cover
ATAPI packet commands and Multiword DMA (`#2524`).

## ATA driver overlay ([#70](https://github.com/khawkins98/SheepStation/issues/70))

Unix builds serve the current clean-room driver from memory by default on
eligible disks. Check `[ATA-OVERLAY]` for the source hash and sector counts.
Confirm the actual boot or mount separately. For a raw comparison, use a
private copy and `--env NS_ATA_DRIVER_OVERLAY=0` with an explicit profile.
The diagnostic switch deliberately exposes the old bytes, which can prevent
startup or leave the exchange volume invisible.

The build generates the map template and payload from `apm.py` and
`ata_driver.py`. Append each new padded SHA-256 to `PADDED_IDENTITIES` and
retain the previous releases. The backend requires a canonical seven-entry
layout, an exact historical digest, valid boot checksum and zero reserve where
the driver grows. Partition 7 can be the original free space or the appended
HFS volume of a legacy combined Mac. Only block 0, map entry 2 and the union
of the old and new loaded sectors change in the guest view. ATAPI is separate.

Opening the image never writes the refreshed driver. Guest writes still go
to the backing file. A write touching substituted sectors drops the entire
overlay for that attachment. Before repartitioning, use `sheep media
refresh-driver` to make a current copy. Writing only some virtual metadata
back to the original can leave an inconsistent driver.

Raw snapshots retain ATA v1. The v2 block binds the substituted sectors to
their device slots. Restore requires the same view. For an older raw snapshot
of an eligible disk, use the raw switch. Invalidating an overlay prevents
snapshotting until a fresh boot because RAM can still contain the driver.
