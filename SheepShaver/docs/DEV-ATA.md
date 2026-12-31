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

**One writer per image.** Two guests writing one HFS+ image corrupt it. `AtaBackendOpenFile`
therefore takes an exclusive, non-blocking `flock(2)` on every image it opens read-write, and keeps
it until the backend closes. Guest Restart does not close the backend, so the lock holds across it.

| Case | Result |
|---|---|
| Something else is using the image | `[ATA] IN-USE: holder=...` names the file and what to do, then the engine exits with code 70. This applies to the master and the slave image. There is no retry. |
| The image is read-only to this user | Opens read-only without a lock. Several readers can share it. |
| The volume does not support locks | One `[ATA] NOTE:` line, then the image opens unprotected. |
| The engine exits, crashes, or is killed | The lock ends with the process. Descriptors are `O_CLOEXEC`, so helper programs cannot keep it. |

The lock is advisory. It does not stop a plain `open()`, `cp`, or `cp -c`, and snapshots depend on
that. While a Mac runs, macOS refuses to mount its image. While an image is mounted, even
read-only, a Mac that needs it does not start. USB storage and Zip images (`usb_mass_storage.cpp`,
`dev_atapi.cpp`) do not take this lock.

`holder` says what is using the image, as far as the engine can tell (`src/Unix/ata_image_open.cpp`):

| `holder` | Meaning | How the engine knows |
|---|---|---|
| `mac` | Another Mac is using it, or an earlier run of the same Mac that is still closing | Another process of this same program has the file open for writing |
| `macos` | macOS has it mounted or attached | The I/O Registry lists the file as an attached disk image |
| `self` | It is this Mac's other disk | This process already has the file open for writing |
| `unknown` | Another program, or the engine cannot see which | None of the above. Always the answer on Linux |

SheepStation reads this word to choose its message (`SheepStation/core/src/boot_admission.rs`).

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

`make test_ata_image_lock` covers the one-writer lock: a second writer, readers, a volume without
locks, an interrupted call, a rejected image, helper processes, and an `O_EXLOCK` holder.
`make test_newworld_machine` covers the stop: the message, the exit code, and each `holder`,
including both ways macOS attaches an image.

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
Both versions refuse to save while an acknowledged PIO sector is still
buffered in an unfinished write batch. Retry once disk activity has settled.

### Driver lifecycle

`ata-driver/atadisk.s` defines the current driver. `ata_driver.py` carries its
reproducible payload and the padded hashes of previous releases. Old images
supply their own historical bytes. The emulator ships no old implementations.
`apm.py` defines the disk layout. `gen_ata_overlay.py` builds the Unix backend's
read-only data from those sources. `sheeplib/media.py` owns inspection and
copy upgrades. The app delegates to `sheep` and has no separate migration.

| Stored driver | Normal launch | Permanent upgrade |
| --- | --- | --- |
| Current | Read as stored | None needed |
| Known older, eligible | Serve current from memory | Optional refreshed copy |
| Known older, copy-only or outside overlay bounds | `sheep` stops and shows recovery | Refresh a copy if validation succeeds |
| Unknown generated | Warn and read as stored | Preserve until identified |
| Apple, third-party or unrecognized | Read as stored | Outside this mechanism |

These are normal native `sheep` launches, including explicit device 1 images.
Direct emulator and slot launches bypass CLI admission. Their backend serves
ineligible disks raw. Snapshot restore and the diagnostic stale-driver override
can downgrade a CLI refusal to a warning. Neither changes snapshot validation.

### Upgrade an existing image

Shut down the guest fully and disconnect the disk from other guests. If a
saved session matters, resume it with its original build and disk first, then
shut down. From the repository root, choose a new output path and run the
copy step only for a recognized older driver.

```sh
SheepShaver/tools/sheep media inspect "Old Mac.dsk"
SheepShaver/tools/sheep media refresh-driver "Old Mac.dsk" -o "Updated Mac.dsk"
SheepShaver/tools/sheep media inspect "Updated Mac.dsk"
```

The converter checks that the partition map is complete, the driver has its
own extent and any space needed for growth is zero-filled. It patches only
the loaded driver, descriptor size, boot size and checksum. A known digest
alone cannot authorize a write. If those checks fail, preserve the original.
Do not use `--force` to work around a refusal.

Confirm the copy reports `current`. Import it as a new Mac or reconnect it
as the removable disk. Cold boot and check Finder and your files before
switching over. Keep the original for rollback. New writes to the copy do
not propagate back. Make new snapshots after switching. If validation fails,
keep the original and investigate the layout before doing anything else.

### Release and retirement

The [#70 release audit](https://github.com/khawkins98/SheepStation/issues/70)
found six distinct payloads in the private archive's `ata_driver.py` history
through `021c100c`. For each revision, hash the decoded payload with SHA-256
after zero-padding to a 512-byte boundary. Five digests are in
`PADDED_IDENTITIES`. The sixth, `e9f4eb88`, appeared in `155b7344` (archive
#526) and was superseded by `b1f2e481` in `207aef16` (#560).

All three private tags `v0.1.0-alpha.1` through `v0.1.0-alpha.3` and public
`v1.0.0-rc.1` contain `51051b20`. None of those releases used `e9f4eb88`.
Development builds may have created disks with it. Keep those disks on
the unknown-driver path (warn and read as stored) pending evidence from
a disk or release and validation of the layout and upgrade.

1. For a new payload, reproduce it from assembly, append its padded digest to
   `PADDED_IDENTITIES` and extend the history pin in `test_driver_history`.
   Verify the previous release against copy upgrades and compare default and
   raw boots in system, secondary and exchange roles. Refresh managed test
   assets under new names and update their manifest hashes.
2. **Automatic support to copy-only.** No digest expires by age. Leave support
   enabled until a release review records all of the following for that digest.
   - A tested copy upgrade for every supported layout preserves volume bytes,
     leaves the original intact and produces a current driver. Cold boot the
     upgraded system to Finder and open upgraded secondary and exchange volumes.
   - No managed asset or supported default profile still depends on substitution
     for that digest. Check the asset manifest, `sheep doctor` and e2e preflight.
   - Publish the affected hashes, copy command, last compatible build and steps
     for resuming old snapshots and shutting down before migration.
3. **Apply and verify.** Add only the reviewed full padded digest to
   `COPY_ONLY_IDENTITIES`, retain it in `PADDED_IDENTITIES` and rebuild. Verify
   the backend no longer substitutes it, ordinary launches request conversion,
   and inspection and offline upgrade still work. Run `test_file_overlay_matches_refresh`,
   `test_retired_driver_keeps_copy_upgrade` and the fixed secondary regression.
   Roll back by removing the digest from the copy-only set and rebuilding.
4. **Delete legacy runtime code separately.** An old layout can still carry
   a newer driver. Remove a layout branch only when no supported disk, profile
   or snapshot needs it. Remove the backend and launcher branches together,
   keep refusal and offline conversion coverage, and verify other layouts still
   work. Removing the last historical digest from automatic service does not
   retire the common overlay needed for future releases.
5. **Snapshot readers have their own lifetime.** Keep each reader while its
   format is supported. ATA v1 is still written for raw disks. Stop producing a
   format and publish its restore or migration path before ending support.
   Reject unsupported saves explicitly. Never silently cold boot a saved Mac.
