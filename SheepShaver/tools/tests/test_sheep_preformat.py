"""Tests for the pre-formatted system-disk builder (#2640).

Policy #2527: NO Apple bytes here. Every "resource" is synthetic, the installer is a synthetic
APM + classic-HFS image built below, and the pin table is computed from the synthetic bodies.
newfs_hfs is never run: a fake formatter stands in, so these tests run on any CI host and
without the user's installer (check with NS_SHEEP_ISO_922=/nonexistent and an empty HOME).
"""
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import apm
import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import hfs, preformat as pf

TOOLS = Path(__file__).resolve().parents[1]
BS = 512


def synthetic_resources():
    """(source, type, id) -> body for every pinned key; distinct, recognisable, non-Apple bytes."""
    out = {}
    for (source, rtype, rid), (size, _digest) in pf.PINNED.items():
        seed = f"synthetic {source} {rtype} {rid} ".encode()
        out[(source, rtype, rid)] = (seed * (size // len(seed) + 1))[:size]
    return out


def synthetic_pins(resources):
    return {key: (len(body), hashlib.sha256(body).hexdigest()) for key, body in resources.items()}


def fork_for(source, resources):
    items = [(rtype, rid, body) for (src, rtype, rid), body in resources.items() if src == source]
    items.append(("STR ", 128, b"unrelated resource"))
    return pf.build_resource_fork(items)


def _key(parent, name):
    enc = name.encode("mac_roman")
    body = struct.pack(">BIB", 0, parent, len(enc)) + enc
    key = bytes([len(body)]) + body
    return key + (b"\0" if len(key) % 2 else b"")


def _folder(parent, name, cnid):
    return _key(parent, name) + struct.pack(">BBHHI", 1, 0, 0, 0, cnid) + bytes(60)


def _file(parent, name, cnid, rlen, rstart, rcount):
    data = bytearray(102)
    data[0] = 2
    struct.pack_into(">I", data, 20, cnid)
    struct.pack_into(">I", data, 36, rlen)
    struct.pack_into(">HH", data, 86, rstart, rcount)
    return _key(parent, name) + bytes(data)


def synthetic_hfs(forks, *, drive_setup=True):
    """A classic HFS volume: :System Folder:{System, Mac OS ROM} and :Utilities:Drive Setup."""
    node = 1024
    alblst, ab = 8, 512
    placed, cursor = {}, 8                      # allocation blocks 0..7: catalog (8 x 512 B)
    for name, fork in forks.items():
        count = -(-len(fork) // ab)
        placed[name] = (cursor, count)
        cursor += count
    records = [_folder(1, "Synthetic CD", 2), _folder(2, "System Folder", 16),
               _folder(2, "Utilities", 17)]
    where = {"System": (16, 20), "Mac OS ROM": (16, 21), "Drive Setup": (17, 22)}
    for name, fork in forks.items():
        if name == "Drive Setup" and not drive_setup:
            continue
        parent, cnid = where[name]
        records.append(_file(parent, name, cnid, len(fork), *placed[name]))
    leaf = bytearray(node)
    struct.pack_into(">b", leaf, 8, -1)
    leaf[9] = 1
    struct.pack_into(">H", leaf, 10, len(records))
    offs, at = [14], 14
    for r in records:
        leaf[at:at + len(r)] = r
        at += len(r)
        offs.append(at)
    for i, v in enumerate(offs):
        struct.pack_into(">H", leaf, node - 2 * (i + 1), v)
    header = bytearray(node)
    struct.pack_into(">b", header, 8, 1)
    struct.pack_into(">HIIIIH", header, 14, 1, 1, len(records), 1, 1, node)
    catalog = bytes(header) + bytes(leaf)
    image = bytearray((alblst + cursor) * BS)
    mdb = bytearray(BS)
    struct.pack_into(">H", mdb, 0, hfs.MDB_SIG)
    struct.pack_into(">HI", mdb, 18, cursor, ab)
    struct.pack_into(">H", mdb, 28, alblst)
    struct.pack_into(">I", mdb, 146, len(catalog))
    struct.pack_into(">HH", mdb, 150, 0, len(catalog) // ab)
    image[1024:1024 + BS] = mdb
    base = alblst * BS
    image[base:base + len(catalog)] = catalog
    for name, fork in forks.items():
        start = base + placed[name][0] * ab
        image[start:start + len(fork)] = fork
    return bytes(image)


def synthetic_iso(path, resources, **kw):
    forks = {"System": fork_for("system", resources), "Mac OS ROM": fork_for("rom", resources),
             "Drive Setup": fork_for("drive-setup", resources)}
    volume = synthetic_hfs(forks, **kw)
    start = 64
    head = bytearray(start * BS)
    struct.pack_into(">HHI", head, 0, 0x4552, 2048, (start * BS + len(volume)) // 2048)
    for i, (pstart, count, ptype) in enumerate(((1, 2, b"Apple_partition_map"),
                                                (start, len(volume) // BS, b"Apple_HFS")), 1):
        e = bytearray(BS)
        struct.pack_into(">2sHIII", e, 0, b"PM", 0, 2, pstart, count)
        e[48:48 + len(ptype)] = ptype
        head[i * BS:(i + 1) * BS] = e
    Path(path).write_bytes(bytes(head) + volume)
    return Path(path)


def fake_formatter(image, partition, name):
    """Stand-in for newfs_hfs: a minimal HFS+ header whose catalog pointer normalise can patch."""
    with open(image, "r+b") as fp:
        fp.seek(partition * BS)
        start, _count = struct.unpack(">II", fp.read(16)[8:16])
        h = bytearray(BS)
        h[:2] = b"H+"
        struct.pack_into(">I", h, 0x10, 0x12345678)       # createDate
        struct.pack_into(">I", h, 0x28, 4096)             # blockSize
        struct.pack_into(">II", h, 0x70 + 2 * 80 + 16, 10, 1)
        fp.seek(start * BS + 1024)
        fp.write(h)


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.res = synthetic_resources()
        self.pins = synthetic_pins(self.res)
        self.iso = synthetic_iso(self.dir / "installer.iso", self.res)

    def tearDown(self):
        self.tmp.cleanup()


class ResourceForkTests(Case):
    def test_round_trip_keeps_bodies_and_measured_attributes(self):
        items = [("vers", 1, b"one"), ("boot", 2, b"two"), ("vers", 2, b"three")]
        parsed = pf.parse_resource_fork(pf.build_resource_fork(items))
        self.assertEqual(parsed[("vers", 1)], (0xE0, b"one"))
        self.assertEqual(parsed[("boot", 2)], (0x50, b"two"))
        self.assertEqual(parsed[("vers", 2)], (0x20, b"three"))

    def test_truncated_or_out_of_bounds_fork_is_refused(self):
        fork = pf.build_resource_fork([("vers", 1, b"x" * 64)])
        for bad in (b"", fork[:10], fork[:300]):
            with self.assertRaises(pf.PreformatError):
                pf.parse_resource_fork(bad)


class IsoTests(Case):
    def test_reads_every_pinned_piece_from_a_matching_installer(self):
        pieces = pf.read_iso(self.iso, self.pins)
        self.assertEqual(pieces.ata_driver, self.res[("drive-setup", "MDVR", 200)])
        self.assertEqual(pieces.boot_blocks, self.res[("system", "boot", 1)])
        stub = pf.parse_resource_fork(pieces.system_fork)
        self.assertEqual(stub[("boot", 2)][1], self.res[("system", "boot", 22460)])
        self.assertEqual(stub[("vers", 2)][1], self.res[("rom", "vers", 2)])
        self.assertEqual(stub[("free", 0)][1], bytes(4096))

    def test_mismatched_resource_is_refused_by_name(self):
        res = dict(self.res)
        body = bytearray(res[("drive-setup", "ptDR", 129)])
        body[0] ^= 1
        res[("drive-setup", "ptDR", 129)] = bytes(body)
        iso = synthetic_iso(self.dir / "other.iso", res)
        with self.assertRaisesRegex(pf.PreformatError, "Drive Setup 'ptDR' 129 does not match"):
            pf.read_iso(iso, self.pins)

    def test_real_pins_refuse_a_synthetic_installer(self):
        with self.assertRaisesRegex(pf.PreformatError, "does not match the supported 9.2.2"):
            pf.read_iso(self.iso)

    def test_missing_drive_setup_and_non_apm_media_are_refused(self):
        iso = synthetic_iso(self.dir / "nods.iso", self.res, drive_setup=False)
        with self.assertRaisesRegex(pf.PreformatError, "no Drive Setup"):
            pf.read_iso(iso, self.pins)
        plain = self.dir / "plain.iso"
        plain.write_bytes(bytes(64 * BS))
        with self.assertRaisesRegex(pf.PreformatError, "no Apple partition map"):
            pf.read_iso(plain, self.pins)


class GeometryTests(unittest.TestCase):
    def test_matches_both_measured_drive_setup_wrappers(self):
        g2 = pf.geometry(2 << 30)
        self.assertEqual((g2.part_sectors, g2.alloc_bytes, g2.alloc_blocks, g2.embed_blocks),
                         (4193071, 32768, 65516, 65511))
        g4 = pf.geometry(4 << 30)
        self.assertEqual((g4.part_sectors, g4.alloc_bytes, g4.alloc_blocks, g4.embed_blocks),
                         (8387375, 69632, 61671, 61666))

    def test_every_offered_size_is_a_valid_wrapper(self):
        for gib in range(2, 33):
            with self.subTest(gib=gib):
                g = pf.geometry(gib << 30)
                self.assertEqual(g.alloc_bytes % 4096, 0)
                self.assertLessEqual(g.alloc_blocks, pf.MAX_WRAPPER_BLOCKS)
                self.assertGreater(g.alloc_bytes, 22724)          # the System stub fits one block
                end = pf.WR_ALBLST + g.alloc_blocks * (g.alloc_bytes // BS)
                self.assertLessEqual(end, g.part_sectors - 2)     # alternate MDB stays outside
                self.assertEqual(g.embedded_first_sector + g.embedded_sectors,
                                 pf.PART_START + end)
                self.assertLessEqual(-(-g.alloc_blocks // 4096), pf.WR_ALBLST - 3)  # bitmap fits

    def test_unsupported_sizes_are_refused(self):
        for size in ((1 << 30), (33 << 30), (4 << 30) + 512, 0):
            with self.subTest(size=size), self.assertRaises(pf.PreformatError):
                pf.geometry(size)


class BuildTests(Case):
    def test_builds_a_disk_with_drive_setup_layout(self):
        out = pf.build(self.iso, self.dir / "system.dsk", 4 << 30, pins=self.pins,
                       formatter=fake_formatter)
        self.assertEqual(out.stat().st_size, 4 << 30)
        with out.open("rb") as fp:
            head = fp.read(64 * BS)
            _, parts = apm.parse(head)
            self.assertEqual([p.type for p in parts], [
                "Apple_partition_map", "Apple_Driver_ATA", "Apple_Driver_ATA",
                "Apple_Driver_IOKit", "Apple_Patches", "Apple_HFS", "Apple_Free"])
            self.assertEqual((parts[5].start, parts[5].count), (1216, 8387375))
            fp.seek(118 * BS)
            driver = fp.read(34 * BS)
            self.assertEqual(driver[24], 0x44)
            self.assertEqual(struct.unpack_from(">I", head, 3 * BS + 116)[0], apm.boot_cksum(driver))
            # The wrapper is ordinary classic HFS that our own reader can walk.
            vol = hfs.HfsVolume(fp, base=1216 * BS, size=parts[5].count * BS)
            self.assertEqual(vol.volname, "Macintosh HD")
            self.assertEqual(vol.mdb[0x7C:0x7E], b"H+")
            files, _ = vol.catalog_records()
            system = next(f for f in files if f.name == "System")
            stub = pf.read_iso(self.iso, self.pins).system_fork
            self.assertEqual(vol.read_fork(system, resource=True), stub)
            fp.seek(1216 * BS)
            self.assertEqual(fp.read(1024), self.res[("system", "boot", 1)])
        self.assertEqual([p.name for p in self.dir.iterdir() if p.name.startswith(".")], [])

    def test_every_size_builds(self):
        for gib in (2, 3, 8, 16, 32):
            with self.subTest(gib=gib):
                out = pf.build(self.iso, self.dir / f"s{gib}.dsk", gib << 30, pins=self.pins,
                               formatter=fake_formatter)
                with out.open("rb") as fp:
                    fp.seek(pf.PART_START * BS)
                    vol = hfs.HfsVolume(fp, base=pf.PART_START * BS)
                    self.assertEqual(vol.al_blk_siz, pf.geometry(gib << 30).alloc_bytes)
                out.unlink()

    def test_formatter_failure_leaves_nothing_and_existing_output_untouched(self):
        target = self.dir / "system.dsk"
        target.write_bytes(b"previous")

        def broken(*_a):
            raise OSError("newfs_hfs vanished")
        with self.assertRaisesRegex(pf.PreformatError, "newfs_hfs vanished"):
            pf.build(self.iso, target, 4 << 30, force=True, pins=self.pins, formatter=broken)
        self.assertEqual(target.read_bytes(), b"previous")
        self.assertEqual(sorted(p.name for p in self.dir.iterdir()), ["installer.iso", "system.dsk"])

    def test_existing_output_needs_force(self):
        target = self.dir / "system.dsk"
        target.write_bytes(b"x")
        with self.assertRaisesRegex(pf.PreformatError, "output exists"):
            pf.build(self.iso, target, 4 << 30, pins=self.pins, formatter=fake_formatter)


class VolumeNameTests(unittest.TestCase):
    """#2653: the volume is named after the Mac, within HFS's rules."""

    def test_sanitising_rules(self):
        cases = {
            "Ken's Test: Mac 9": "Ken's Test Mac 9",       # separator between words dropped
            "10:30": "10-30",                               # bare separator -> dash
            "Work/Play": "Work-Play",
            "A" * 40: "A" * 27,                             # 27 Mac Roman bytes
            "Twenty-six characters ab c d": "Twenty-six characters ab c",  # cut, then trimmed
            "\U0001F411 Sheep \U0001F411": "Sheep",        # emoji dropped
            "Caf\u00e9 \u2019Mac\u2019": "Caf\u00e9 \u2019Mac\u2019",  # Mac Roman kept as is
            "\u0141\u00f3d\u017a": "\u00f3dz",              # decomposable -> base letter
            "  tab\there\nnew  ": "tab here new",
        }
        for raw, want in cases.items():
            with self.subTest(raw=raw):
                got = pf.volume_name_for(raw)
                self.assertEqual(got, want)
                encoded = got.encode("mac_roman")
                self.assertTrue(0 < len(encoded) <= 27)
                self.assertNotIn(b":", encoded)

    def test_empty_result_falls_back_to_macintosh_hd(self):
        for raw in (None, "", "   ", "\U0001F600\U0001F600", "\u65e5\u672c\u8a9e", "\x00\x07"):
            with self.subTest(raw=raw):
                self.assertEqual(pf.volume_name_for(raw), "Macintosh HD")


class NamedBuildTests(Case):
    def test_wrapper_partition_and_hfsplus_all_carry_the_name(self):
        seen = []

        def recording(image, partition, name):
            seen.append(name)
            fake_formatter(image, partition, name)
        name = pf.volume_name_for("Ken's Test: Mac 9")
        out = pf.build(self.iso, self.dir / "named.dsk", 2 << 30, pins=self.pins, name=name,
                       formatter=recording)
        self.assertEqual(seen, ["Ken's Test Mac 9"])        # newfs_hfs -v (embedded HFS+)
        with out.open("rb") as fp:
            _, parts = apm.parse(fp.read(64 * BS))
            self.assertEqual(parts[5].name, "Ken's Test Mac 9")
            vol = hfs.HfsVolume(fp, base=pf.PART_START * BS, size=parts[5].count * BS)
            self.assertEqual(vol.volname, "Ken's Test Mac 9")   # HFS wrapper MDB

    def test_non_mac_roman_name_is_refused_unsanitised(self):
        with self.assertRaises((pf.PreformatError, UnicodeEncodeError)):
            pf.build(self.iso, self.dir / "bad.dsk", 2 << 30, pins=self.pins,
                     name="\U0001F411", formatter=fake_formatter)


class RollbackTests(unittest.TestCase):
    def test_rollback_values(self):
        self.assertEqual(pf.rollback_requested({}), (False, None))
        self.assertEqual(pf.rollback_requested({pf.ROLLBACK_ENV: "1"}), (False, None))
        forced, receipt = pf.rollback_requested({pf.ROLLBACK_ENV: "0"})
        self.assertTrue(forced)
        self.assertIn("rollback", receipt)
        forced, receipt = pf.rollback_requested({pf.ROLLBACK_ENV: "off"})
        self.assertFalse(forced)
        self.assertIn("REFUSED", receipt)


class CliFallbackTests(Case):
    """`sheep media create --preformat-from` must always produce a disk."""

    def sheep(self, *args, env=None):
        full = {**os.environ, **(env or {})}
        return subprocess.run([sys.executable, str(TOOLS / "core/sheep"), *args], capture_output=True,
                              text=True, env=full, timeout=120)

    def test_refused_installer_falls_back_to_blank_with_reason(self):
        out = self.dir / "system.dsk"
        r = self.sheep("media", "create", str(out), "--size", "4G", "--preformat-from",
                       str(self.iso), "--volume-name", "Ken's Test: Mac 9", "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        result = json.loads(r.stdout)
        self.assertEqual(result["format"], "blank")
        self.assertIn("does not match", result["fallbackReason"])
        self.assertIn("[PREFORMAT] fallback", r.stderr)
        self.assertIsNone(result["volumeName"])              # Drive Setup names a blank disk
        self.assertEqual(out.stat().st_size, 4 << 30)
        with out.open("rb") as fp:
            self.assertEqual(fp.read(4096), bytes(4096))

    def test_rollback_forces_blank_without_reading_the_installer(self):
        out = self.dir / "system.dsk"
        r = self.sheep("media", "create", str(out), "--size", "4G", "--preformat-from",
                       str(self.dir / "absent.iso"), "--json", env={pf.ROLLBACK_ENV: "0"})
        self.assertEqual(r.returncode, 0, r.stderr)
        result = json.loads(r.stdout)
        self.assertEqual(result["format"], "blank")
        self.assertIn("rollback", result["fallbackReason"])

    def test_preformat_check_reports_not_ready(self):
        r = self.sheep("media", "preformat-check", str(self.iso), "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["ready"], False)


def _raw_key(parent, raw_name):
    body = struct.pack(">BIB", 0, parent, len(raw_name)) + raw_name
    key = bytes([len(body)]) + body
    return key + (b"\0" if len(key) % 2 else b"")


def _raw_folder(parent, raw_name, cnid):
    return _raw_key(parent, raw_name) + struct.pack(">BBHHI", 1, 0, 0, 0, cnid) + bytes(60)


def _raw_file(parent, raw_name, cnid, rlen, rstart, rcount, ftype=b"\0\0\0\0", creator=b"\0\0\0\0"):
    data = bytearray(102)
    data[0] = 2
    data[4:8] = ftype
    data[8:12] = creator
    struct.pack_into(">I", data, 20, cnid)
    struct.pack_into(">I", data, 36, rlen)
    struct.pack_into(">HH", data, 86, rstart, rcount)
    return _raw_key(parent, raw_name) + bytes(data)


def synthetic_japanese_iso(path, resources):
    """Build a synthetic Shift-JIS localized OS 9 CD using Finder metadata & 'fld#'/'nfd#'."""
    jp_sys = "システムフォルダ".encode("shift_jis")
    jp_util = "ユーティリティ".encode("shift_jis")
    jp_ds = "ドライブ設定".encode("shift_jis")
    jp_rom = "Mac OS ROM".encode("shift_jis")
    nfd0 = bytearray(struct.pack(">H", 2))
    for ft, loc, pft, nm in ((b"macs", b"spcf", b"blsf", jp_sys), (b"\x9fti\xc4", b"relf", b"root", jp_util)):
        nfd0 += struct.pack(">I4sI4s4s4s4sIB", 0, ft, 0, loc, pft, b"icon", ft, 0, len(nm)) + nm
        if len(nfd0) & 1:
            nfd0.append(0)
    sys_items = [(rt, ri, body) for (src, rt, ri), body in resources.items() if src == "system"]
    sys_items.append(("nfd#", 0, bytes(nfd0)))
    forks = {
        "system": (pf.build_resource_fork(sys_items), 16, 20, b"System", b"zsys", b"MACS"),
        "rom": (fork_for("rom", resources), 16, 21, jp_rom, b"tbxi", b"chrp"),
        "drive-setup": (fork_for("drive-setup", resources), 17, 22, jp_ds, b"APPL", b"drst"),
    }
    node = 1024
    alblst, ab = 8, 512
    placed, cursor = {}, 8
    for tag, (fork, *_rest) in forks.items():
        count = -(-len(fork) // ab)
        placed[tag] = (cursor, count)
        cursor += count
    records = [_raw_folder(1, b"JapaneseCD", 2), _raw_folder(2, jp_sys, 16), _raw_folder(2, jp_util, 17)]
    for tag, (_fork, parent, cnid, rname, ft, cr) in forks.items():
        records.append(_raw_file(parent, rname, cnid, len(_fork), *placed[tag], ftype=ft, creator=cr))
    leaf = bytearray(node)
    struct.pack_into(">b", leaf, 8, -1)
    leaf[9] = 1
    struct.pack_into(">H", leaf, 10, len(records))
    offs, at = [14], 14
    for r in records:
        leaf[at:at + len(r)] = r
        at += len(r)
        offs.append(at)
    for i, v in enumerate(offs):
        struct.pack_into(">H", leaf, node - 2 * (i + 1), v)
    header = bytearray(node)
    struct.pack_into(">b", header, 8, 1)
    struct.pack_into(">HIIIIH", header, 14, 1, 1, len(records), 1, 1, node)
    catalog = bytes(header) + bytes(leaf)
    volume = bytearray((alblst + cursor) * BS)
    mdb = bytearray(BS)
    struct.pack_into(">H", mdb, 0, hfs.MDB_SIG)
    struct.pack_into(">HI", mdb, 18, cursor, ab)
    struct.pack_into(">H", mdb, 28, alblst)
    struct.pack_into(">I", mdb, 92, 16)
    struct.pack_into(">I", mdb, 146, len(catalog))
    struct.pack_into(">HH", mdb, 150, 0, len(catalog) // ab)
    volume[1024:1024 + BS] = mdb
    base = alblst * BS
    volume[base:base + len(catalog)] = catalog
    for tag, (fork, *_rest) in forks.items():
        start = base + placed[tag][0] * ab
        volume[start:start + len(fork)] = fork

    start = 64
    head = bytearray(start * BS)
    struct.pack_into(">HHI", head, 0, 0x4552, 2048, (start * BS + len(volume)) // 2048)
    for i, (pstart, count, ptype) in enumerate(((1, 2, b"Apple_partition_map"),
                                                (start, len(volume) // BS, b"Apple_HFS")), 1):
        e = bytearray(BS)
        struct.pack_into(">2sHIII", e, 0, b"PM", 0, 2, pstart, count)
        e[48:48 + len(ptype)] = ptype
        head[i * BS:(i + 1) * BS] = e
    Path(path).write_bytes(bytes(head) + bytes(volume))
    return Path(path)


class LocalizedIsoTests(Case):
    def _structural_resources(self):
        res = dict(self.res)
        res[("system", "boot", 1)] = b"LK" + bytes(1022)
        res[("system", "itlc", 0)] = struct.pack(">H", 1) + bytes(46)
        res[("system", "vers", 1)] = struct.pack(">BBBBHB", 0x09, 0x22, 0x80, 0, 0, 5) + b"9.2.2"
        res[("rom", "vers", 2)] = struct.pack(">BBBBHB", 0x01, 0x00, 0x80, 0, 0, 3) + b"1.0"
        res[("drive-setup", "ptDR", 129)] = b"\x60\x00" + bytes(1022)
        res[("drive-setup", "MDVR", 200)] = b"\x60\x00" + bytes(2046)
        res[("drive-setup", "pDES", 1000)] = b"ruby" + bytes(78)
        res[("drive-setup", "pDES", 1001)] = b"mesh" + bytes(78)
        res[("drive-setup", "ptch", 1024)] = bytes(6) + b"ptch" + bytes(32)
        res[("drive-setup", "ptch", 1025)] = bytes(6) + b"ptch" + bytes(32)
        return res

    def test_localized_japanese_iso_resolves_without_english_folder_names(self):
        jp_res = self._structural_resources()
        jp_pins = synthetic_pins(jp_res)
        jp_iso = synthetic_japanese_iso(self.dir / "jp.iso", jp_res)

        pieces = pf.read_iso(jp_iso, jp_pins)
        self.assertEqual(pieces.boot_blocks, jp_res[("system", "boot", 1)])
        self.assertEqual(pieces.ata_driver, jp_res[("drive-setup", "MDVR", 200)])

        # Default PINNED SHA-256 verification must still refuse non-universal media.
        with self.assertRaisesRegex(pf.PreformatError, "does not match the supported 9.2.2"):
            pf.read_iso(jp_iso)

    def test_unpinned_localized_mode_requires_explicit_structural_signatures(self):
        jp_res = self._structural_resources()
        jp_iso = synthetic_japanese_iso(self.dir / "jp-unpinned.iso", jp_res)
        pieces = pf.read_iso(jp_iso, pins=None, allow_localized_unpinned=True)
        self.assertEqual(pieces.patch_chain, jp_res[("drive-setup", "ptDR", 129)])

        # Passing pins=None without explicit allow_localized_unpinned is refused.
        with self.assertRaisesRegex(pf.PreformatError, "PINNED verification table is required"):
            pf.read_iso(jp_iso, pins=None)

        # Corrupting 'ptDR' 68k branch signature must fail structural validation.
        bad_res = dict(jp_res)
        bad_res[("drive-setup", "ptDR", 129)] = b"\x00\x00" + bytes(1022)
        bad_iso = synthetic_japanese_iso(self.dir / "jp-bad-ptdr.iso", bad_res)
        with self.assertRaisesRegex(pf.PreformatError, "Drive Setup 'ptDR' 129 failed"):
            pf.read_iso(bad_iso, pins=None, allow_localized_unpinned=True)


if __name__ == "__main__":
    unittest.main()
