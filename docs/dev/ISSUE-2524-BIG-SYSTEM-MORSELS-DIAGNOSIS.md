# Issue #2524 Diagnosis: "Big System Morsels" Read Failure in Mac OS 9.2.2 Installer

**Status:** Diagnosed (no `dev_atapi.cpp` transport defect found; guest I/O split and scheduling-window trigger documented for follow-up).
**Target media:** `macos-922-uni.iso` (`Mac OS 9.2.2` Universal installer) onto 4 GiB / 2 GiB APFS-cloned HFS+ target disks.
**Cross-checked on:** QEMU `11.0.2` (`mac99`, `G4` TCG oracle), SheepStation `e0604880` (ATAPI MWDMA pass) + archived `i2524` PIO & `i3493` MWDMA failures, and Ptolemy `v1.0-gold` (`0f2112f4`, 6 failures + 6 passes).

## 1. Failure Symptom and Source-Media Layout

During `Mac OS Install` on `macos-922-uni.iso`, `Installer Engine` (`CNID=1888`, PEF `Joy!peffpwpc`) occasionally aborts mid-copy and displays `STR# 520` index `[32]`:

> Problems were encountered reading the source file "Big System Morsels". Installation cannot continue.

Read-only inspection of `macos-922-uni.iso` confirms `Big System Morsels` (`CNID=1899`) is intact and contiguous on the source CD:

- Resource fork length: `6,954,903` bytes (`249` resource types, `2,074` resources), spanning `LBA 216,729..220,125` (`data_off=0x100`, `data_len=6924314`, `map_off=0x69a91a`, `map_len=30333`).
- `Mac OS Install` copies `Big System Morsels` resources in **reverse alphabetical resource-type order** (`'ñtbl'` down through `'icl8'`, `'hdlg'`, `'gpch'`, `'fovr'`, etc.), which maps to descending CD LBAs from `220,125` toward `216,729`.
- Two key resources in the failure window are both **uncompressed** and intact in the source ISO:
  - `'fovr' -20157` (`'PCCard'`): fork offset `0x1b7c50..0x1d2d70`, `110,876` bytes (`attrs=0x50`, `resProtected | resPreload`, valid PEF header `Joy!peffpwpc`), spanning `LBA 217,608..217,662` (`55` LBAs total: partial block `217,608` plus `54` blocks `217,609..217,662`).
  - `'icl8' -16509`: fork offset `0x273626..0x273a2a`, `1,024` bytes (`attrs=0x20`, uncompressed), spanning `LBA 217,983..217,984`.

## 2. Cross-Emulator ATAPI & Target-Disk Witnesses

| Environment / Run | Outcome | `READ(12)` Behavior at `'fovr' -20157` (`LBA 217,608..217,662`) | Transport / Sense Errors | Target `/System Folder/System` State |
| :--- | :--- | :--- | :--- | :--- |
| QEMU `11.0.2` (`mac99`, `G4`) | Completed `Big System Morsels` (`1,138` reads, `3,772` blocks) | `217608 cnt=1` -> `217609 cnt=45` -> `217654 cnt=9` (`54` blocks) | `0` | N/A (continued past `LBA 216,729`) |
| SheepStation `e0604880` (MWDMA) | `INSTALL_PASS` (`83.5 s`, copy `55.26 s`, `1,133` BSM reads, `3,772` blocks) | `217608 cnt=1` -> `217609 cnt=45 (dma=1 bcl=63488)` -> `217654 cnt=9` (`54` blocks) | `0` | Completed |
| SheepStation `i3493` `ON-01-failed-dialog` (MWDMA) | `READ_ERROR_2524` (`17.2 s` after Start, `read12=6367`) | Failed at `read12=6367` (`[6320]` in clean trace + Drive Setup delta), `116,953,088` DMA bytes | `0` (`berr=0`, `nonbenign_chk=0`, `ATA-DBDMA failures=0`; `[HB] [WARN: cpu starved]`, `1` schedule `RESYNC`) | Incomplete |
| SheepStation `i2524-20261019` (PIO ATAPI) | `READ_ERROR_2524` (`2/67` soak failures) | PIO ATAPI | `0` | Flushed at `113` types / `864` resources (`'icl8'` ending `-16506`, `0` `'fovr'` flushed) |
| Ptolemy `v1.0-gold` (`6/6` failures across unpaced, `1x` CD-paced, `25%`/`50%` CPU) | `READ_ERROR_2524` (`6,745` `READ(12)`s, `117.6 MiB` alloc) | `1` (`217608`) -> **`18` (`0x12`) -> `11` (`0x0b`)** (`29` blocks), then `02, 01, 01, 02` (error UI); **never reads remaining `25` blocks** | `0` (`status=0 sense=0/00/00`, `ata_err=0`) | Retained `target.dsk` flushed at `113` types / `862` resources (`'icl8'` ending `-16482`) |
| Ptolemy `v1.0-gold` (`6` passing runs) | `INSTALL_PASS` (`13,274..13,314` `READ(12)`s) | Completed all `54` blocks via varying splits (`19+11+24`, `19+11+1+23`, `20+11+1+22`, `11+11+1+31`, `16+6+32`, `27+2+2+1+2+20`) | `0` (`status=0 sense=0/00/00`) | Completed |

### Key Sequence Details

1. **Block-for-block match before `'fovr' -20157`:** Up through `LBA 217,608` (`[6318]` in SheepStation, `#6,738` in Ptolemy), QEMU `mac99`, SheepStation `e0604880`, Ptolemy FAIL, and Ptolemy PASS (`cpu25-w2/unpaced-2`) emit the **exact same** `READ(12)` block-count sequence:
   `[1, 9, 1, 3, 1, 1, 74, 1, 5, 1, 2, 1, 1, 1, 2, 1, 1, 2, 1, 1, 1, 2, 1, 1, 1, 3, 1, 36, 1, 6, 1, 2, 1, 28, 1, 8, 1, 9, 1]`.
   Notice this includes `74` blocks (`151,552` bytes for `'gpch' 144` at `LBA 217,774`), `36` blocks (`'fovr' 50`), and `28` blocks (`'fovr' 6`), all succeeding cleanly with `bcl=63488`.
2. **Exact abort signature on `'fovr' -20157`:** All `6` Ptolemy failures split `'fovr' -20157` (`54` blocks from `LBA 217,609`) at `18 + 11` (`29` blocks), receive `status=0 sense=0/00/00`, and immediately abort without issuing `READ(12)` for the final `25` blocks (`LBA 217,638..217,662`), switching straight to `02, 01, 01, 02` (`Installer Engine` error dialog resources).
3. **Why target `/System Folder/System` stops around `'icl8'`:** Inspecting the retained Ptolemy `ptolemy-fail2` target disk (`target.dsk`) with `SheepShaver/tools/diagnostics/ns_hfs_disk_receipt.py` shows `/System Folder/System` (`4,341,660` bytes) flushed with `862` resources (`'icl8'` ending at `-16482`), matching the `864`-resource flush (`'icl8' -16506`) seen in SheepStation's `failed-target-System.rsrc`. Because `Big System Morsels` is copied only ~`150 ms` ahead of `'fovr' -20157` (`[6188..6236]` for `'icl8'` vs `[6318..6320]` for `'fovr' -20157` in SheepStation's monotonic trace), the on-disk `System` resource map merely reflects the last periodic `UpdateResFile` flush before `'fovr' -20157` failed in memory.
4. **Scheduling sensitivity:** Even on the passing SheepStation MWDMA trace, a `51.19 ms` host gap appeared inside `'fovr' -20186` between `LBA 217,598 cnt=3` (`0.28 ms` delta) and `LBA 217,601 cnt=8` (QEMU issued `2 + 1 + 8` there). In SheepStation's `i3493` MWDMA failure (`read12=6367`), `boot.log` recorded `[HB] [WARN: cpu starved]` and `[TICK-HEALTH] WARNING 1 schedule RESYNCs`. On Ptolemy, CPU pacing (`PT_CPU_SPEED=25`) and CD pacing (`1x`) reduced failure frequency (`1/3` and `1/4` vs `0/2` unpaced) but did not eliminate the `18 + 11` failure path.

## 3. Conclusions and Next Investigation Step

1. **Ruled out:**
   - Source ISO data corruption or compressed-resource decoding failure (`'fovr' -20157` is uncompressed PEF).
   - `dev_atapi.cpp` `byte_count_limit` truncation, sense error, or MWDMA-only hardware bug: `#2524` occurs across SheepStation PIO (`2/67`), SheepStation MWDMA (`i3493`), and Ptolemy (`0/2` unpaced, `1/3` @25% CPU) with **zero** ATAPI/ATA/DMA errors or nonbenign sense, and `74`-block (`151,552` B) `READ(12)`s with `bcl=63488` succeed right before `'fovr' -20157`.
2. **Root-cause location:** The abort originates in the guest I/O / scheduling / buffer-splitting path (`Installer Engine` / Mac OS 9 `File Manager` / `AppleCD/DVD Driver`) during `'fovr' -20157`'s `54`-block read when guest I/O splits along the `18 + 11` (`29`-block) boundary or hits a concurrent host-scheduling / timer starvation window.
3. **Recommended follow-up:** Instrument inside the guest around `PBRead` / `AppleCD/DVD Driver` / `Installer Engine` specifically on `READ(12)` `#6,319` (`LBA 217,609`) under deterministic reproduction (or trace why `Installer Engine` aborts after the `18 + 11` split despite `status=0` from ATAPI) before attempting any emulator workaround.
