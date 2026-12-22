#!/usr/bin/env python3
# craft-bootable-ata-disk.py — assemble a bootable APM ATA disk for the HEAVY boot.
#
# WHY THIS EXISTS
# --------------
# The NewWorld ROM `.ATALoad` path needs a disk that is simultaneously:
#   (1) an Apple Partition Map (APM) disk with an `Apple_Driver_ATA` partition
#       (so `.ATALoad` can transfer + execute the LBA-64 disk driver), AND
#   (2) bootable — an `Apple_HFS` partition with `'LK'` boot blocks and a blessed
#       System Folder, so the ROM boot-device loop exits and mounts + boots.
# Bare-HFS disks have no APM or loadable media driver. The 9.2.1 install ISO is APM +
# bootable but carries `Apple_Driver_ATAPI` (CD class), so `.ATALoad` finds no ATA
# hard-disk driver when that image is presented as ATA.
#
# THE PRIMARY METHOD (#365): wrap a bare-HFS image in a generated DDM/APM and NewSheep's
# reproducibly assembled, clean-room 68k ATA driver. The HFS bytes are copied exactly
# into a partition-relative location; no Apple disk-driver bytes or driver donor are
# inputs. The committed payload lets crafting remain stdlib-only, while CI rebuilds it
# from `ata-driver/atadisk.s` with GNU m68k binutils and requires byte equality.
#
# HISTORICAL COMPATIBILITY: the old `--driver-donor` + `--hfs-donor` raw-splice
# mode remains available for reproducing the original s418 experiment. It takes a
# Drive-Setup prefix through its first HFS slot, substitutes a bootable HFS partition,
# and repairs the DDM/APM metadata. It is no longer required for crafting or booting.
#
# NOTE: the resulting disk contains a proprietary System (extracted from a Mac OS ISO);
# it is NOT committable. Only this recipe and the clean-room driver are.
#
# SCOPE: this script authors the boot disk. `apm-tool graft` remains the general path
# for adding data volumes to an existing APM disk.
#
# USAGE (donor-free, #365):
#   craft-bootable-ata-disk.py --hfs BARE-HFS.dsk --out OUT.dsk
#
# HISTORICAL COMPATIBILITY:
#   craft-bootable-ata-disk.py --driver-donor <donor> --hfs-donor ISO.iso --out OUT.dsk
#
#   The donor is the HISTORICAL asset `driver-donor-ata` (#359) -- get its path with:
#       SheepShaver/tools/sheep resolve driver-donor-ata
#   Only its first 1216 blocks (608 KiB) are read, which is why the archived artifact is a
#   prefix rather than the 128 MiB image it came from. The earlier #359 interpretation of
#   its trailing bytes as install-time addresses was withdrawn: #365 proved the whole
#   loaded image is checksum-covered. None of those bytes inform the clean-room driver.
#   Regeneration procedure: docs/newworld-boot/BOOT-MEDIA-FORMATS.md.
#     [--driver-part N]   # APM index of the Apple_HFS slot to overwrite in the driver
#                         #   donor (default: auto = first Apple_HFS)
#     [--hfs-part N]      # APM index of the bootable Apple_HFS in the HFS donor
#                         #   (default: auto = first Apple_HFS whose block0 == 'LK')
#     [--name STR]        # volume/partition name to stamp (default: the HFS volume name)
#     [--force]           # overwrite an existing --out

import argparse, struct, os, shutil, sys

_TOOLS = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
for _sub in (_TOOLS, os.path.join(_TOOLS, "core")):
    if _sub not in sys.path:
        sys.path.insert(0, _sub)
import apm as apm_lib
import ata_driver

BS = 512
PM_SIG = 0x504D   # 'PM'
DDM_SIG = 0x4552  # 'ER'
LK = 0x4C4B       # HFS boot-block signature
BD = 0x4244       # HFS MDB signature


def read_block(path, n):
    with open(path, 'rb') as f:
        f.seek(n * BS)
        return f.read(BS)


def parse_apm(path):
    """Return (ddm_drvr_count, [partition dicts]) for an APM disk image."""
    ddm = read_block(path, 0)
    sig = struct.unpack('>H', ddm[:2])[0]
    if sig != DDM_SIG:
        sys.exit(f"{path}: block 0 is not an APM DDM ('ER'), got {sig:#06x}")
    map_cnt = struct.unpack('>I', read_block(path, 1)[4:8])[0]
    parts = []
    for i in range(1, map_cnt + 1):
        pm = read_block(path, i)
        if struct.unpack('>H', pm[:2])[0] != PM_SIG:
            break
        start, cnt = struct.unpack('>II', pm[8:16])
        name = pm[16:48].split(b'\0')[0].decode('latin1', 'replace')
        ptype = pm[48:80].split(b'\0')[0].decode('latin1', 'replace')
        status = struct.unpack('>I', pm[88:92])[0]
        parts.append(dict(idx=i, start=start, cnt=cnt, name=name,
                          type=ptype, status=status))
    return map_cnt, parts


def hfs_volname(path, part_start):
    mdb = read_block(path, part_start + 2)  # HFS MDB at partition block 2
    if struct.unpack('>H', mdb[:2])[0] != BD:
        return None
    ln = mdb[0x24]
    return mdb[0x25:0x25 + ln].decode('latin1', 'replace')


def hfs_blessed(path, part_start):
    mdb = read_block(path, part_start + 2)
    return struct.unpack('>I', mdb[0x5C:0x60])[0]  # drFndrInfo[0] = System Folder dir ID


def find_hfs(parts, need_lk, path, want_idx):
    for p in parts:
        if want_idx is not None and p['idx'] != want_idx:
            continue
        if p['type'] != 'Apple_HFS':
            continue
        if need_lk:
            b0 = struct.unpack('>H', read_block(path, p['start'])[:2])[0]
            if b0 != LK:
                continue
        return p
    return None


def craft_synthetic(a):
    """Stream a bare-HFS image behind the generated #365 APM/driver prefix."""
    if a.driver_donor:
        sys.exit("--hfs is the donor-free path; do not also pass --driver-donor")
    hfs_bytes = os.path.getsize(a.hfs)
    hfs_blocks = (hfs_bytes + BS - 1) // BS
    with open(a.hfs, "rb") as f:
        head = f.read(3 * BS)
    if len(head) < 3 * BS or not apm_lib.is_lk(head, 0):
        sys.exit(f"{a.hfs}: not a bootable bare-HFS image ('LK' boot blocks missing)")
    if struct.unpack_from(">H", head, 2 * BS)[0] != BD:
        sys.exit(f"{a.hfs}: HFS master directory block ('BD') missing")
    blessed = apm_lib.hfs_blessed(head, 0)
    if not blessed:
        print(f"WARNING: {a.hfs} has no blessed System Folder "
              "(drFndrInfo[0]=0) — may not boot", file=sys.stderr)
    vname = a.name or apm_lib.hfs_volname(head, 0) or "Untitled"
    driver = ata_driver.driver_image()
    prefix = apm_lib.synthetic_apm_prefix(
        hfs_blocks, driver, writable=a.writable, name=vname
    )
    total_blocks = apm_lib.SYNTH_HFS_START + hfs_blocks + 16

    print(f"HFS input     : {a.hfs}  ('{vname}', {hfs_blocks} blks, "
          f"blessed dir {blessed})")
    print(f"ATA driver    : NewSheep clean-room {ata_driver.DRIVER_SHA256}")
    print(f"output        : {a.out}  ({total_blocks} blocks = "
          f"{total_blocks * BS // 1024 // 1024} MB)")

    with open(a.out, "wb") as out:
        out.write(prefix)
        with open(a.hfs, "rb") as source:
            shutil.copyfileobj(source, out, 1 << 20)
        out.write(b"\0" * (hfs_blocks * BS - hfs_bytes))
        out.write(b"\0" * (16 * BS))

    lk = struct.unpack(">H", read_block(a.out, apm_lib.SYNTH_HFS_START)[:2])[0]
    ok = lk == LK and os.path.getsize(a.out) == total_blocks * BS
    print(f"verify        : p6 Apple_HFS block0={lk:#06x} "
          f"({'LK - BOOTABLE' if lk == LK else 'NOT LK'}) -> "
          f"{'OK' if ok else 'FAILED'}")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(
        description="Craft a bootable APM ATA disk (clean-room driver + bare HFS, "
                    "or historical donor splice)."
    )
    ap.add_argument('--driver-donor',
                    help='HISTORICAL: APM disk with Apple_Driver_ATA partitions')
    hfs_input = ap.add_mutually_exclusive_group(required=True)
    hfs_input.add_argument('--hfs',
                           help='bootable bare-HFS image (donor-free default path)')
    hfs_input.add_argument('--hfs-donor',
                           help='HISTORICAL: APM disk/ISO with a bootable Apple_HFS partition')
    ap.add_argument('--out', required=True, help='output disk image')
    ap.add_argument('--driver-part', type=int, default=None, help='APM index of the Apple_HFS slot in the driver donor (default: first)')
    ap.add_argument('--hfs-part', type=int, default=None, help='APM index of the bootable Apple_HFS in the HFS donor (default: first LK)')
    ap.add_argument('--name', default=None, help='volume/partition name to stamp')
    ap.add_argument('--writable', action='store_true',
                    help='mark the HFS partition writable (pmPartStatus bit5). Default is '
                         'LOCKED: a CD-sourced System (xboo id=1 present) bombs with '
                         'SysError $76 ("original media") unless the boot volume mounts '
                         'write-protected. See the pmPartStatus note in the code.')
    ap.add_argument('--force', action='store_true')
    a = ap.parse_args()

    if os.path.exists(a.out) and not a.force:
        sys.exit(f"{a.out} exists (use --force)")

    if a.hfs:
        sys.exit(craft_synthetic(a))
    if not a.driver_donor:
        sys.exit("--hfs-donor is the historical splice path and also requires "
                 "--driver-donor; use --hfs for donor-free crafting")

    _, dparts = parse_apm(a.driver_donor)
    dhfs = find_hfs(dparts, False, a.driver_donor, a.driver_part)
    if not dhfs:
        sys.exit(f"{a.driver_donor}: no Apple_HFS partition to overwrite")
    if not any(p['type'] == 'Apple_Driver_ATA' for p in dparts):
        sys.exit(f"{a.driver_donor}: no Apple_Driver_ATA partition — .ATALoad would find no ATA driver")

    _, hparts = parse_apm(a.hfs_donor)
    hhfs = find_hfs(hparts, True, a.hfs_donor, a.hfs_part)
    if not hhfs:
        sys.exit(f"{a.hfs_donor}: no bootable Apple_HFS ('LK' boot blocks) partition")
    blessed = hfs_blessed(a.hfs_donor, hhfs['start'])
    if not blessed:
        print(f"WARNING: {a.hfs_donor} HFS has no blessed System Folder (drFndrInfo[0]=0) — may not boot", file=sys.stderr)
    vname = a.name or hfs_volname(a.hfs_donor, hhfs['start']) or 'Untitled'

    hfs_start = dhfs['start']                 # keep the driver donor's HFS start block
    hfs_cnt = hhfs['cnt']                     # size of the donor's HFS
    free_start = hfs_start + hfs_cnt
    free_cnt = 16
    total = free_start + free_cnt

    print(f"driver donor : {a.driver_donor}  (HFS slot p{dhfs['idx']} @block {hfs_start})")
    print(f"HFS donor    : {a.hfs_donor}  (p{hhfs['idx']} '{vname}' @block {hhfs['start']}, {hfs_cnt} blks, blessed dir {blessed})")
    print(f"output       : {a.out}  ({total} blocks = {total*BS//1024//1024} MB)")

    with open(a.out, 'wb') as out:
        # (1) driver donor blocks 0..hfs_start-1 verbatim: DDM + map + Apple_Driver_ATA + ...
        with open(a.driver_donor, 'rb') as f:
            head = bytearray(f.read(hfs_start * BS))
        # patch DDM sbBlkCount (+4) to the new total-1 (match Drive Setup's convention)
        struct.pack_into('>I', head, 4, total - 1)
        # patch the spliced HFS partition-map entry (block = dhfs idx)
        p = dhfs['idx'] * BS
        struct.pack_into('>I', head, p + 8, hfs_start)               # pmPyPartStart
        struct.pack_into('>I', head, p + 12, hfs_cnt)                # pmPartBlkCnt
        head[p + 16:p + 48] = vname.encode('latin1', 'replace')[:31].ljust(32, b'\0')
        head[p + 48:p + 80] = b'Apple_HFS'.ljust(32, b'\0')          # pmPartType
        struct.pack_into('>I', head, p + 80, 0)                      # pmLgDataStart
        struct.pack_into('>I', head, p + 84, hfs_cnt)               # pmDataCnt
        # pmPartStatus: the WRITABLE bit (0x20) is CLEAR by default. The CD-mastered
        # 9.2.1 System carries an 'xboo' id=1 resource that arms the boot id=3
        # "original media" gate: _SysError($76) = the boot-screen bomb (#317) unless
        # the boot volume mounts hardware-locked. The chain is all-authentic: the
        # spliced .ATADisk driver maps pmPartStatus bit5 -> DQE write-protect flag
        # (drvB 0x127e-0x1290) -> _MountVol -> vcbAtrb bit7 -> gate passes (and HFS
        # never writes to the volume, so the read-only mount is self-consistent,
        # exactly like the real install-CD boot). A writable splice bombs with
        # SysError 118 at the boot screen (s426). Use --writable only for an HFS
        # donor whose System lacks 'xboo' (e.g. a genuine HD install).
        status = 0x40000077 if a.writable else 0x40000057
        struct.pack_into('>I', head, p + 88, status)                # pmPartStatus (bootable HFS)
        # relocate a trailing Apple_Free after the new HFS if a next entry exists
        nxt = next((q for q in dparts if q['idx'] == dhfs['idx'] + 1), None)
        if nxt:
            q = nxt['idx'] * BS
            struct.pack_into('>I', head, q + 8, free_start)
            struct.pack_into('>I', head, q + 12, free_cnt)
            struct.pack_into('>I', head, q + 84, free_cnt)
        out.write(head)
        # (2) the donor's bootable HFS, streamed in
        with open(a.hfs_donor, 'rb') as f:
            f.seek(hhfs['start'] * BS)
            left = hfs_cnt * BS
            while left > 0:
                chunk = f.read(min(1 << 20, left))
                if not chunk:
                    break
                out.write(chunk)
                left -= len(chunk)
            if left:
                out.write(b'\0' * left)
        # (3) trailing Apple_Free padding
        out.write(b'\0' * (free_cnt * BS))

    # verify
    _, vparts = parse_apm(a.out)
    vhfs = next((q for q in vparts if q['idx'] == dhfs['idx']), None)
    lk = struct.unpack('>H', read_block(a.out, hfs_start)[:2])[0]
    ok = vhfs and vhfs['type'] == 'Apple_HFS' and lk == LK
    print(f"verify       : p{dhfs['idx']} type={vhfs['type']!r} block0={lk:#06x} "
          f"({'LK - BOOTABLE' if lk == LK else 'NOT LK'})  -> {'OK' if ok else 'FAILED'}")
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
