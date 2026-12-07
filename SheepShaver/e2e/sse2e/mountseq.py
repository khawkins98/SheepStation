"""mountseq - model the ROM mount read-SEQUENCE and prove the transport can serve it.

WHY THIS EXISTS (the #194 need it serves):
    bootvol.py answers "is image X structurally a blessed, loadable NewWorld 9.x boot
    volume" - it proves the mount-critical STRUCTURES exist. That is necessary but it does
    NOT prove the host-side .Disk transport (shared/disk.cpp DiskPrime) can actually SERVE
    those structures to the ROM: DiskPrime rejects any read whose byte position or length is
    not a 512-byte multiple (paramErr, disk.cpp:330-331) and any read past the volume
    (readErr, disk.cpp:337-339). This module walks the exact ordered sequence of block reads
    the ROM's _MountVol / StartBoot path issues to mount + load the System, routes every one
    of them through a faithful model of DiskPrime's semantics, and confirms each read is
    transport-legal AND lands on a well-formed structure. That is the "the transport serves
    what the mount will request" half of the #194 substrate, testable offline NOW.

WHY THIS WAY (the design choice):
    A validating TransportFile wraps the raw image and enforces DiskPrime's two guards on
    EVERY read (512-alignment of volume-relative position + length; in-bounds vs the drive's
    512-byte block count). We then feed that same wrapper to bootvol.HfsVolume so the *entire*
    catalog-B-tree + extents-overflow + fork reconstruction the reader performs is checked
    against the transport contract - not just the handful of landmark reads we name explicitly.
    If any read the mount reconstruction needs were mis-aligned or out of bounds, DiskPrime
    would paramErr/readErr it on a live boot; here it raises, failing the walk. This mirrors
    the C++ transport exactly: DiskPrime validates the VOLUME-RELATIVE position (the driver
    arg from dCtlPosition / ioPosOffset) and only then adds info->start_byte for the pread, so
    TransportFile validates the relative offset and adds start_byte for the underlying seek.

    Reads are modeled as byte position + length (DiskPrime's contract) rather than "block
    numbers" because DiskPrime itself works in bytes: the File Manager issues 512-multiple
    byte reads and DiskPrime only requires 512-alignment, it does not impose a fixed sector.
    HFS structures are allocation-block granular and alBlkSiz is always a 512 multiple
    (measured macos922.dsk = 6144 = 12*512), so alloc-block reads are inherently legal - this
    walk MEASURES that rather than assuming it.

ALTERNATIVES CONSIDERED AND REJECTED:
    (a) Re-assert "structures exist" (what bootvol already does) - insufficient: it never
        exercises the transport's alignment/bounds contract, so a structure reachable only by
        an illegal read would pass yet fail on a live mount.
    (b) Boot the emulator and watch DiskPrime serve the reads - BLOCKED by #201 (the accl
        heap-walk park 0x50035fd0 sits UPSTREAM of _MountVol; A2 Task-0 measured), and not a
        unit test. This offline model is the only way to verify the read-sequence now.
    (c) Modify shared/disk.cpp to log its reads - rejected: additive runtime change with no
        offline test value, and we cannot reach _MountVol anyway (see (b)).

DEPENDENCIES + BLOCKERS:
    Verifies the HOST-side transport (proven: shared/disk.cpp boots OldWorld 8.6) serves the
    exact reads the NewWorld mount will request from a 9.x volume. The GUEST-side producer
    that drives those reads (InstallDiskClassicNW, NS_M18_DISK_CLASSIC in rom_patches.cpp) and
    the end-to-end mount are BLOCKED by #201. What IS provable now: given a valid image, the
    transport can serve every mount-critical read - which this module measures.

REFERENCES: shared/disk.cpp (DiskPrime, find_hfs_partition);
    TN1189 "The Monster Disk Driver Technote"; Inside Macintosh: Files ch.2 (HFS, boot blocks,
    MDB, B-trees); docs/archive/2026-07/planning/newsheep/2026-07-09-substrate-option1-build-plan.md;
    PR #211 (https://github.com/khawkins98/NewSheep/pull/211); issue #194.
"""

from __future__ import annotations

import os
import struct
from dataclasses import dataclass, field

from sse2e import bootvol


class TransportParamErr(Exception):
    """Mirror of DiskPrime's paramErr: a read whose position or length is not 512-aligned.

    disk.cpp:330  if ((length & 0x1ff) || (position & 0x1ff)) return paramErr;
    """


class TransportReadErr(Exception):
    """Mirror of DiskPrime's readErr: a read that runs past the drive's block count.

    disk.cpp:337-339  actual = Sys_read(...); if (actual != length) return readErr;
    A read starting at/after EOF or extending past it returns a short read -> readErr.
    """


@dataclass
class ReadStep:
    """One transport read the mount path issues, as DiskPrime sees it.

    position/length are VOLUME-RELATIVE bytes (the driver's dCtlPosition arg, before
    start_byte is added) - exactly what DiskPrime validates.
    """
    name: str
    position: int
    length: int
    ok: bool
    note: str = ""


class TransportFile:
    """File-like wrapper enforcing DiskPrime's read contract on every access.

    Faithful to shared/disk.cpp DiskPrime: validates the volume-relative position + length
    for 512-alignment (paramErr) and in-bounds vs num_blocks*512 (readErr), then performs the
    pread at start_byte + position. Records each served read as a ReadStep so the mount
    sequence is an inspectable trace. seek()/read() interface so bootvol.HfsVolume drives it
    unchanged (every catalog/extent/fork read it makes is validated).
    """

    def __init__(self, fh, start_byte: int, num_blocks: int, log: list):
        self._fh = fh
        self.start_byte = start_byte
        self.num_blocks = num_blocks
        self._log = log
        self._pos = 0
        self._pending_name = None

    def label_next(self, name: str):
        """Name the next read (landmark reads announce themselves; incidental reads are
        auto-labeled by their offset)."""
        self._pending_name = name

    def seek(self, off: int):
        # DiskPrime takes an absolute volume-relative position per call; HfsVolume seeks then
        # reads, so we capture the seek target as that position.
        self._pos = off - self.start_byte  # HfsVolume seeks to base+off; recover relative off

    def read(self, n: int) -> bytes:
        position = self._pos
        name = self._pending_name or ("read@0x%x" % position)
        self._pending_name = None
        # Guard 1: 512-alignment of both position and length (DiskPrime paramErr).
        if (position & 0x1ff) or (n & 0x1ff):
            self._log.append(ReadStep(name, position, n, False, "paramErr: not 512-aligned"))
            raise TransportParamErr(
                "%s: position=0x%x length=0x%x not 512-aligned" % (name, position, n))
        # Guard 2: in-bounds vs the drive's 512-byte block count (DiskPrime readErr on short read).
        end_block = (position + n) // 512
        if position < 0 or end_block > self.num_blocks:
            self._log.append(ReadStep(name, position, n, False,
                                      "readErr: past drive (block %d > %d)" % (end_block, self.num_blocks)))
            raise TransportReadErr(
                "%s: read past drive end (position=0x%x length=0x%x)" % (name, position, n))
        self._fh.seek(self.start_byte + position)
        data = self._fh.read(n)
        if len(data) != n:  # underlying short read also maps to readErr
            self._log.append(ReadStep(name, position, n, False, "readErr: short read"))
            raise TransportReadErr("%s: short read" % name)
        self._log.append(ReadStep(name, position, n, True))
        self._pos += n
        return data


# Boot blocks occupy logical blocks 0-1 = 1024 bytes; StartBoot reads them as a unit.
BOOT_BLOCKS_LEN = 1024
# The HFS MDB (Master Directory Block) is logical block 2 = byte 1024, one 512-byte block.
MDB_POSITION = 1024
MDB_LEN = 512


@dataclass
class MountReadSequence:
    """Result of walking the ROM mount read-sequence through the transport model."""
    path: str
    served: bool                      # every mount-critical read was transport-legal + well-formed
    steps: list = field(default_factory=list)
    volume_name: str = ""
    blessed_cnid: int = 0
    system_folder_name: str | None = None
    system_version: str | None = None
    boot_resource_ids: tuple = ()
    error: str | None = None          # first transport/parse failure, if any

    @property
    def all_reads_512_aligned(self) -> bool:
        return all((s.position & 0x1ff) == 0 and (s.length & 0x1ff) == 0 for s in self.steps)

    @property
    def all_reads_in_bounds(self) -> bool:
        return all(s.ok or "readErr" not in s.note for s in self.steps)


def walk_mount_read_sequence(path: str) -> MountReadSequence:
    """Issue the exact ordered reads the ROM mount path makes, each via the transport model.

    Sequence (grounded in TN1189 + Inside Macintosh: Files, mapped to DiskPrime reads):
      1. Boot blocks   - logical blocks 0-1 (pos 0, len 1024): 'LK' sig + bbEntry branch.
      2. MDB           - logical block 2 (pos 1024, len 512): 'BD' sig; yields alBlkSiz,
                         alBlSt, blessed CNID, and the catalog + extents-overflow extents.
      3. Catalog B-tree - read via alloc-block extents (drCTExtRec): header node -> leaf node(s)
                         to find the blessed System Folder and the System file's catalog record.
      4. Extents-overflow B-tree - read via drXTExtRec if the System fork is fragmented.
      5. System resource fork - read via the file's fork extents: resource map -> 'boot' resource
                         (the loadable boot code StartBoot runs next).

    Every read is served by TransportFile, so a non-512-aligned or out-of-bounds read anywhere
    in the reconstruction fails the walk exactly as DiskPrime would reject it on a live boot.
    """
    log: list = []
    result = MountReadSequence(path=path, served=False, steps=log)
    try:
        with open(path, "rb") as fh:
            num_blocks = os.path.getsize(path) // 512
            # start_byte: bare HFS = 0. (APM would scan the partition map; every project image
            # is bare HFS at base 0, matching find_hfs_partition's flat-image fallback.)
            tf = TransportFile(fh, start_byte=0, num_blocks=num_blocks, log=log)

            # Step 1: boot blocks (logical blocks 0-1).
            tf.seek(0)
            tf.label_next("boot-blocks (blk 0-1)")
            bb_bytes = tf.read(BOOT_BLOCKS_LEN)
            boot_block = bootvol.parse_boot_block(bb_bytes)
            if not boot_block.valid:
                result.error = "boot blocks: no 'LK' signature at block 0"
                return result
            if not boot_block.has_boot_code:
                result.error = "boot blocks: bbEntry == 0 (no runnable boot code)"
                return result

            # Step 2: MDB (logical block 2). Route through the transport; then hand the SAME
            # validating handle to HfsVolume so every subsequent catalog/extent/fork read is
            # checked too. (HfsVolume reads the MDB itself at 1024 on construction -> recorded.)
            tf.label_next("MDB (blk 2)")
            vol = bootvol.HfsVolume(tf, base=0)
            result.volume_name = vol.volname
            result.blessed_cnid = vol.blessed
            if vol.blessed == 0:
                result.error = "MDB: drFndrInfo[0] == 0 (volume not blessed)"
                return result

            # Step 3: catalog B-tree (drCTExtRec extents). HfsVolume.catalog_records() reads the
            # header node + leaf chain via the transport; label the whole catalog read.
            tf.label_next("catalog B-tree (drCTExtRec)")
            files, folders = vol.catalog_records()
            sf_name = next((f.name for f in folders if f.dirid == vol.blessed), None)
            in_blessed = {f.name: f for f in files if f.parent == vol.blessed}
            sysf = in_blessed.get("System")
            result.system_folder_name = sf_name
            if sf_name is None or sysf is None:
                result.error = "catalog: blessed folder %r does not resolve to a System file" % sf_name
                return result

            # Step 4+5: System file forks (resource fork -> 'vers' + 'boot'). read_fork triggers
            # the extents-overflow B-tree read (drXTExtRec) if needed; both go through transport.
            tf.label_next("extents-overflow + System rsrc fork")
            vers = vol.read_vers(sysf)
            result.system_version = vers[1] if vers else None
            boot_ids = tuple(vol.read_resource_ids(sysf, b"boot"))
            result.boot_resource_ids = boot_ids
            if not boot_ids:
                result.error = "System file carries no 'boot' resource (not loadable)"
                return result

            # Every mount-critical read was served (transport-legal) and well-formed.
            result.served = all(s.ok for s in log)
            if not result.served:
                bad = next((s for s in log if not s.ok), None)
                result.error = "transport rejected a read: %s (%s)" % (bad.name, bad.note) if bad else "unserved read"
            return result
    except (TransportParamErr, TransportReadErr) as e:
        result.error = "transport: %s" % e
        return result
    except (ValueError, IndexError, struct.error) as e:  # malformed structure
        result.error = "parse: %s" % e
        return result


# ---------------------------------------------------------------------------
# CLI: print the modeled mount read-sequence for a candidate image.
# ---------------------------------------------------------------------------
def _main(argv):
    if not argv:
        print("usage: python -m sse2e.mountseq <image.dsk> [<image.dsk> ...]")
        return 2
    rc = 0
    for p in argv:
        seq = walk_mount_read_sequence(p)
        name = p.split("/")[-1]
        print("=== %s ===" % name)
        print("  volume=%r blessed=%s sysFolder=%r sysVers=%s boot=%s" % (
            seq.volume_name, seq.blessed_cnid, seq.system_folder_name,
            seq.system_version, list(seq.boot_resource_ids)))
        for s in seq.steps:
            print("  %-34s pos=0x%08x len=0x%06x  %s%s" % (
                s.name, s.position, s.length,
                "OK" if s.ok else "REJECT", (" - " + s.note) if s.note else ""))
        verdict = "TRANSPORT-SERVES-MOUNT" if seq.served else ("FAILED: " + (seq.error or "?"))
        print("  => %s" % verdict)
        if not seq.served:
            rc = 1
    return rc


if __name__ == "__main__":
    import sys
    raise SystemExit(_main(sys.argv[1:]))
