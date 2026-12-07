"""bootvol - host-side HFS-standard boot-volume validator for epic #194.

WHY THIS EXISTS (the #194 need it serves):
    Epic #194 (disk-load substrate) can only pay off if the boot .dsk we hand the ROM is a
    real, mountable, blessed NewWorld 9.x boot volume carrying a loadable System file. The
    end-to-end mount is BLOCKED by #201 (a #194-gated deadlock; see below), so we cannot yet
    prove "this image mounts" by booting. This module proves the *transport + image* are
    mount-ready OFFLINE: it reads the same structures shared/disk.cpp's find_hfs_partition()
    reads (block-0 signature, partition map / bare-HFS volume header) and then walks the HFS
    catalog to confirm the blessed System Folder + a loadable "System" file exist, reading the
    System file's 'vers' resource for the measured OS version.

    ROM-MOUNT READINESS (the fuller model): "has a 9.x System" is necessary but not what the
    ROM's StartBoot/_MountVol actually consumes to mount+boot a volume. This validator now
    models the three structures StartBoot reads, grounded in TN1189 + Inside Macintosh: Files:
      1. Boot blocks (logical blocks 0-1): the BootBlkHdr - 'LK'/0x4C4B signature, bbEntry
         (branch into the boot code), and the System/Finder file names (bbSysName/bbShellName).
      2. Blessed System Folder: the HFS MDB drFndrInfo[0] = the dirID of the boot System
         Folder; it must be non-zero AND resolve to a real folder holding the System file.
      3. Loadability: the System file must carry the 'boot' resource StartBoot loads next.
    is_rom_mount_ready folds all three onto is_newworld_9x. It is STRUCTURAL host-side
    readiness only; whether the 9.0.1 ROM loads THIS System end-to-end stays #201-deferred.

WHY THIS WAY (the design choice):
    Pure host-side byte parsing, no guest and no OS mount. macOS 26 dropped HFS-standard
    ('BD') read support, so hdiutil/Finder cannot mount these images at all - parsing the
    on-disk structures directly is the only way to get a MEASURED verdict (truth-protocol:
    volume *names* lie - macos-8-6.dsk is named "Mac Test" but its System file reads 8.6).
    It mirrors the C++ transport's partition logic so the offline test and the live reader
    validate the same contract.

ALTERNATIVES CONSIDERED AND REJECTED:
    (a) hdiutil attach + read /Volumes - NO-GO: macOS 26 refuses HFS-standard images
        ("image not recognised"); even attach fails.
    (b) Boot the emulator and inspect the mounted volume - BLOCKED by #201 (cannot reach
        _MountVol), and far slower / not a unit test.
    (c) Trust volume names / file counts - rejected as non-measured (names are unreliable).

DEPENDENCIES + BLOCKERS:
    This validator is the isolated, unit-testable half of the #194 substrate. Its sibling -
    the guest-side Path-1 .Disk producer (InstallDiskClassicNW, NS_M18_DISK_CLASSIC in
    rom_patches.cpp) - links the Drive Queue so a mount can find the volume, but integration
    to a booted mount is BLOCKED by #201 (the accl heap-walk park 0x50035fd0 sits upstream of
    _MountVol). Until that breaks, "does image X actually boot under the ROM" stays deferred;
    what IS testable now is "is image X structurally a valid, blessed, loadable NewWorld 9.x
    boot volume", which is exactly what this module answers.

REFERENCES: docs/archive/2026-07/planning/newsheep/2026-07-09-substrate-option1-build-plan.md;
    A2 Task-0 docs/archive/2026-07/planning/newsheep/2026-07-09-substrate-A2-producer-task0.md;
    PR #211 (https://github.com/khawkins98/NewSheep/pull/211); issue #194.
"""

from __future__ import annotations

import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

# The production ``sheep`` front door and this E2E validator share one HFS
# catalog/extents parser. e2e is deliberately not installed as a package, so
# expose SheepShaver/tools for the local test/runtime layout.
TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
from sheeplib import hfs as hfs_reader  # noqa: E402


# ---------------------------------------------------------------------------
# Little parsing primitives (all HFS structures are big-endian)
# ---------------------------------------------------------------------------
def u16(b, o): return struct.unpack_from(">H", b, o)[0]
def s16(b, o): return struct.unpack_from(">h", b, o)[0]
def u32(b, o): return struct.unpack_from(">I", b, o)[0]


# Block-0 signatures the transport distinguishes.
DDR_SIG = 0x4552        # 'ER' Driver Descriptor Record -> APM (partitioned) disk
HFS_BOOTBLK_SIG = 0x4C4B  # 'LK' HFS boot block -> bare HFS volume (no partition map)
PM_SIG = 0x504D         # 'PM' partition map entry
MDB_SIG = hfs_reader.MDB_SIG  # 'BD' HFS Master Directory Block
HFSPLUS_SIG = 0x482B    # 'H+' HFS Plus


def identify_block0(block0: bytes) -> str:
    """Classify the first 512 bytes the way shared/disk.cpp's transport would."""
    sig = u16(block0, 0)
    if sig == DDR_SIG:
        return "apm"          # partitioned; scan the partition map for Apple_HFS
    if sig == HFS_BOOTBLK_SIG:
        return "bare-hfs"     # volume starts at block 0
    if sig == MDB_SIG:
        return "bare-hfs"     # some images have the MDB at 0 with no boot block
    return "unknown"


@dataclass
class BootBlock:
    """The HFS boot-block header (BootBlkHdr, Inside Macintosh: Files 2-59).

    WHY THIS EXISTS (mount-readiness step 1): a blessed *bootable* HFS volume carries a valid
    boot block in logical blocks 0-1. The ROM's StartBoot path reads it to (a) confirm the
    'LK' signature, (b) branch into the boot code at bbEntry, and (c) learn the System and
    Finder file names to load (bbSysName / bbShellName). "Has a 9.x System" is necessary but
    NOT sufficient for the ROM to mount+boot the volume - the boot block is the first thing
    StartBoot actually consumes, so validating it is the true first gate.
    """
    valid: bool          # bbID (@0) == 0x4C4B 'LK'
    entry: int           # bbEntry (@2): 68k entry to the boot code; 0 => no boot code
    version: int         # bbVersion (@6)
    system_name: str     # bbSysName (@10, Str15): the System file StartBoot loads
    finder_name: str     # bbShellName (@26, Str15): the shell/Finder StartBoot launches

    @property
    def has_boot_code(self) -> bool:
        # A real bootable block's bbEntry is a 68k branch into the in-block boot code (e.g.
        # macos922.dsk = 0x60000086 = BRA.W). Zero => the block carries no runnable boot code.
        return self.entry != 0


def parse_boot_block(block0: bytes) -> BootBlock:
    """Parse logical blocks 0-1 as an HFS BootBlkHdr. Returns valid=False if not 'LK'.

    Str15 fields are Pascal strings (1 length byte + up to 15 chars). We clamp the length to
    15 so a garbage length byte on a non-boot block can't over-read.
    """
    if len(block0) < 2 or u16(block0, 0) != HFS_BOOTBLK_SIG:
        return BootBlock(valid=False, entry=0, version=0, system_name="", finder_name="")

    def pstr(o):
        if o >= len(block0):
            return ""
        n = min(block0[o], 15)
        return block0[o + 1:o + 1 + n].decode("mac-roman", "replace")

    return BootBlock(
        valid=True,
        entry=u32(block0, 2) if len(block0) >= 6 else 0,
        version=u16(block0, 6) if len(block0) >= 8 else 0,
        system_name=pstr(10),
        finder_name=pstr(26),
    )


FileRec = hfs_reader.FileRec
FolderRec = hfs_reader.FolderRec
decode_catalog_record = hfs_reader.decode_catalog_record


class HfsVolume(hfs_reader.HfsVolume):
    """Shared HFS reader plus the E2E validator's resource-fork checks."""

    def _read_rsrc_fork(self, filerec):
        if filerec.rlen == 0 or filerec.rlen > 0x8000000:
            return None
        return self.read_fork(filerec, resource=True)

    def read_vers(self, filerec):
        """Return (id, short, long) of the preferred 'vers' resource, or None."""
        rf = self._read_rsrc_fork(filerec)
        return parse_vers_resource(rf) if rf else None

    def read_resource_ids(self, filerec, restype: bytes):
        """Return the sorted list of resource IDs of type `restype` in filerec's rsrc fork.

        WHY (mount-readiness step 3): StartBoot's boot-block code loads the 'boot' resources
        (ID 1/2/3) out of the System file to continue the boot. Confirming the System file
        actually carries a 'boot' resource is the loadability check - a System with no 'boot'
        resource would satisfy the 'vers'-only check yet be un-bootable by the ROM.
        """
        rf = self._read_rsrc_fork(filerec)
        if not rf:
            return []
        return sorted({rid for typ, rid, _body in iter_resources(rf) if typ == restype})


def iter_resources(rf: bytes):
    """Yield (type4, id, body) for every resource in a Mac resource fork.

    Shared low-level walker over the resource map (Inside Macintosh: More Macintosh Toolbox
    1-121). parse_vers_resource() and HfsVolume.read_resource_ids() both build on it so the
    'vers' extraction and the 'boot' loadability check read the map exactly the same way.
    """
    if len(rf) < 16:
        return
    data_off = u32(rf, 0)
    map_off = u32(rf, 4)
    if map_off + 30 > len(rf):
        return
    type_list_off = u16(rf, map_off + 24)
    tlp = map_off + type_list_off
    if tlp + 2 > len(rf):
        return
    num_types = s16(rf, tlp) + 1
    for t in range(num_types):
        ent = tlp + 2 + t * 8
        if ent + 8 > len(rf):
            break
        typ = rf[ent:ent + 4]
        num_refs = s16(rf, ent + 4) + 1
        ref_off = u16(rf, ent + 6)
        for r in range(num_refs):
            rp = tlp + ref_off + r * 12
            if rp + 12 > len(rf):
                break
            rid = s16(rf, rp)
            d_off = u32(rf, rp + 4) & 0xFFFFFF
            dp = data_off + d_off
            if dp + 4 > len(rf):
                continue
            dlen = u32(rf, dp)
            yield typ, rid, rf[dp + 4:dp + 4 + dlen]


def parse_vers_resource(rf: bytes):
    """Parse a Mac resource fork, return the preferred (id 1) 'vers' as (id, short, long)."""
    if not rf:
        return None
    found = {}
    for typ, rid, body in iter_resources(rf):
        if typ != b"vers":
            continue
        if len(body) >= 7:
            short = body[7:7 + body[6]].decode("mac-roman", "replace")
            lp = 7 + body[6]
            long = (body[lp + 1:lp + 1 + body[lp]].decode("mac-roman", "replace")
                    if lp < len(body) else "")
            found[rid] = (short, long)
    if not found:
        return None
    rid = 1 if 1 in found else sorted(found)[0]
    return (rid,) + found[rid]


@dataclass
class BootVolumeVerdict:
    path: str
    image_type: str            # 'bare-hfs' / 'apm' / 'unknown'
    is_hfs: bool
    volume_name: str
    blessed_cnid: int
    system_folder_name: str | None
    has_system_file: bool
    has_finder_file: bool
    has_macos_rom: bool        # NewWorld discriminator (System Folder holds "Mac OS ROM")
    system_version: str | None
    finder_version: str | None
    # --- ROM-mount-readiness fields (appended; default so the failure path stays valid) ---
    # Step 1 (boot blocks): parsed BootBlkHdr from logical blocks 0-1.
    boot_block: BootBlock = field(default_factory=lambda: BootBlock(False, 0, 0, "", ""))
    # Step 2 (blessed folder): drFndrInfo[0] resolves to a real folder that holds "System".
    blessed_folder_resolves: bool = False
    # Step 3 (loadability): the System file carries 'boot' resource(s) StartBoot loads.
    boot_resource_ids: tuple = ()

    @property
    def has_valid_boot_block(self) -> bool:
        """Logical blocks 0-1 are a real 'LK' boot block with runnable boot code."""
        return self.boot_block.valid and self.boot_block.has_boot_code

    @property
    def has_boot_resource(self) -> bool:
        """The System file has at least one 'boot' resource (StartBoot's next read)."""
        return len(self.boot_resource_ids) > 0

    @property
    def is_bootable_hfs(self) -> bool:
        """Structurally a blessed, loadable Mac OS boot volume."""
        return (self.is_hfs and self.blessed_cnid != 0
                and self.has_system_file and self.has_finder_file)

    @property
    def is_newworld_9x(self) -> bool:
        """A valid NewWorld 9.x boot volume: bootable + NewWorld 'Mac OS ROM' + System 9.x."""
        return (self.is_bootable_hfs and self.has_macos_rom
                and (self.system_version or "").startswith("9."))

    @property
    def is_rom_mount_ready(self) -> bool:
        """The fuller check: everything the ROM's StartBoot/_MountVol path actually consumes.

        Beyond is_newworld_9x ("has a blessed 9.x System + Mac OS ROM"), this adds the three
        structures StartBoot reads to *mount and boot* the volume: a valid boot block with
        runnable boot code (step 1), a blessed System Folder that resolves to a real folder
        holding the System (step 2), and a loadable 'boot' resource in that System (step 3).
        NOTE: this is host-side STRUCTURAL readiness only - proving the 9.0.1 NewWorld ROM
        actually loads THIS System end-to-end stays deferred, BLOCKED by #201 (the accl park
        upstream of _MountVol). See module docstring; PR #211, issue #194.
        """
        return (self.is_newworld_9x
                and self.has_valid_boot_block
                and self.blessed_folder_resolves
                and self.has_boot_resource)


def classify_boot_volume(path: str) -> BootVolumeVerdict:
    """Full offline verdict for a raw .dsk image. Reads measured bytes only."""
    with open(path, "rb") as fh:
        block0 = fh.read(512)
        image_type = identify_block0(block0)
        # Step 1: the boot block lives at logical block 0 of the HFS volume. For a bare-HFS
        # image the volume base is 0, so block0 above IS the boot block. (For an APM image the
        # boot block is inside the Apple_HFS partition; we re-read it from the partition base.)
        boot_block = parse_boot_block(block0)
        # Every project image is bare HFS at base 0; APM would scan the map for Apple_HFS.
        base = 0
        if image_type == "apm":
            base = _find_apm_hfs_base(fh)
            fh.seek(base)
            boot_block = parse_boot_block(fh.read(512))
        try:
            vol = HfsVolume(fh, base)
        except ValueError:
            return BootVolumeVerdict(path, image_type, False, "", 0, None,
                                     False, False, False, None, None,
                                     boot_block=boot_block)
        files, folders = vol.catalog_records()
        sf_name = next((f.name for f in folders if f.dirid == vol.blessed), None)
        in_blessed = {f.name: f for f in files if f.parent == vol.blessed}
        sysf = in_blessed.get("System")
        fndr = in_blessed.get("Finder")
        sysv = _short(vol.read_vers(sysf)) if sysf else None
        fndrv = _short(vol.read_vers(fndr)) if fndr else None
        # Step 2: the blessed CNID resolves iff a folder with that dirID exists AND it holds the
        # System file (the ROM finds the System via drFndrInfo[0] -> that folder -> "System").
        blessed_resolves = (vol.blessed != 0 and sf_name is not None and sysf is not None)
        # Step 3: does that System file carry a loadable 'boot' resource?
        boot_ids = tuple(vol.read_resource_ids(sysf, b"boot")) if sysf else ()
        return BootVolumeVerdict(
            path=path, image_type=image_type, is_hfs=True, volume_name=vol.volname,
            blessed_cnid=vol.blessed, system_folder_name=sf_name,
            has_system_file=sysf is not None, has_finder_file=fndr is not None,
            has_macos_rom="Mac OS ROM" in in_blessed,
            system_version=sysv, finder_version=fndrv,
            boot_block=boot_block, blessed_folder_resolves=blessed_resolves,
            boot_resource_ids=boot_ids,
        )


def _short(vers):
    return vers[1] if vers else None


def _find_apm_hfs_base(fh) -> int:
    """Scan an APM partition map for the first Apple_HFS partition; return its byte base."""
    for i in range(1, 64):
        fh.seek(i * 512)
        pm = fh.read(512)
        if len(pm) < 80 or u16(pm, 0) != PM_SIG:
            break
        ptype = pm[48:80].split(b"\0")[0]
        if ptype == b"Apple_HFS":
            return u32(pm, 8) * 512
    return 0


# ---------------------------------------------------------------------------
# CLI: reproducible measured audit (Task 1 of the #194 substrate build)
# ---------------------------------------------------------------------------
def _main(argv):
    if not argv:
        print("usage: python -m sse2e.bootvol <image.dsk> [<image.dsk> ...]")
        return 2
    print("%-40s %-8s %-6s %-7s %-4s %-4s %-6s %s" %
          ("image", "type", "bless", "System", "bb", "rsrc", "rom", "verdict"))
    for p in argv:
        try:
            v = classify_boot_volume(p)
        except Exception as e:  # pragma: no cover - CLI robustness
            print("%-40s ERROR %s" % (p.split("/")[-1], e))
            continue
        # Verdict ladder: mount-ready (fullest) > NewWorld-9.x > bootable-HFS > not-bootable.
        verdict = ("ROM-MOUNT-READY" if v.is_rom_mount_ready
                   else "NewWorld-9.x" if v.is_newworld_9x
                   else "bootable-HFS" if v.is_bootable_hfs
                   else "not-bootable")
        print("%-40s %-8s %-6s %-7s %-4s %-4s %-6s %s" % (
            p.split("/")[-1], v.image_type, v.blessed_cnid,
            v.system_version or "-",
            "ok" if v.has_valid_boot_block else "-",
            "ok" if v.has_boot_resource else "-",
            "ok" if v.has_macos_rom else "-",
            verdict))
    return 0


if __name__ == "__main__":
    import sys
    raise SystemExit(_main(sys.argv[1:]))
