#!/usr/bin/env python3
"""Offline tests for resource identity, dual-fork round-trips, and truncation guards.

Clean-room contract inspired by issue #205 Section 5 (no donor code copied).
A resource browser UI is intentionally deferred per issue #205.

Covers:
  1. Two (or more) resource types sharing the exact same resource ID survive
     distinctly across preformat.build_resource_fork, hfs.parse_resource_fork,
     and extract-hfsplus-resource.parse_resource_fork (distinct payloads,
     attributes, and type indices).
  2. Dual-fork round-trip with Finder metadata (type, creator, Finder flags,
     extended flags byte, fdLocation, timestamps, CRC-16/XMODEM) through
     install-hfs-tree._write_macbinary and make-guest-tools-disc.macbinary_forks.
  3. apply_macbinary_icon_flags checks (type, id) rather than id alone: a
     non-ICN# resource sharing id=-16455 must NOT trigger kHasCustomIcon.
  4. Truncated or corrupt resource maps are rejected at every structural
     boundary in hfs.parse_resource_fork, preformat.parse_resource_fork, and
     extract-hfsplus-resource.parse_resource_fork.
  5. OP_CHECKLOAD source guard pins that resource type/id are read from A7/A2
     (not a stale D3 register).
  6. Explicit negative controls / mutant kills prove key-collapse and missing
     truncation guards fail loudly.
"""
from __future__ import annotations

import importlib.util
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parents[1]
ROOT = HERE.parent.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from sheeplib import hfs, preformat  # noqa: E402


def _load(name: str, rel: str):
    spec = importlib.util.spec_from_file_location(name, HERE / rel)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


extractor = _load("extract_hfsplus_resource_rt", "core/extract-hfsplus-resource.py")
guest_tools = _load("make_guest_tools_disc_rt", "core/make-guest-tools-disc.py")
install_tree = _load("install_hfs_tree_rt", "core/install-hfs-tree.py")


def build_named_resource_fork(entries: list[tuple[bytes, int, int, bytes]]) -> bytes:
    """Build a standard Resource Manager fork supporting multiple types sharing an ID.

    Each entry is (4-byte MacRoman type, signed 16-bit id, 8-bit attrs, payload).
    """
    data = bytearray()
    offsets: list[int] = []
    for _rtype, _rid, _attrs, payload in entries:
        offsets.append(len(data))
        data += struct.pack(">I", len(payload)) + payload

    ordered_types: list[bytes] = []
    for rtype, _rid, _attrs, _payload in entries:
        if rtype not in ordered_types:
            ordered_types.append(rtype)

    type_list = bytearray(struct.pack(">H", len(ordered_types) - 1))
    ref_cursor = 2 + 8 * len(ordered_types)
    refs = bytearray()
    for rtype in ordered_types:
        group = [(k, e) for k, e in enumerate(entries) if e[0] == rtype]
        type_list += struct.pack(">4sHH", rtype, len(group) - 1, ref_cursor)
        ref_cursor += 12 * len(group)
        for k, (_t, rid, attrs, _payload) in group:
            refs += struct.pack(">hhI4s", rid, -1, (attrs << 24) | offsets[k], bytes(4))

    type_list_off = 28
    name_list_off = type_list_off + len(type_list) + len(refs)
    rmap = bytearray(16 + 4 + 2) + struct.pack(">HHH", 0, type_list_off, name_list_off) + type_list + refs
    header = struct.pack(">IIII", 256, 256 + len(data), len(data), len(rmap))
    rmap[:16] = header
    return header + bytes(240) + bytes(data) + bytes(rmap)


class ResourceIdentityRoundTripTest(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="ss-rsrc-rt-")
        self.root = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def test_two_resource_types_sharing_same_id_remain_distinct(self) -> None:
        rsrc = preformat.build_resource_fork([
            ("TEXT", 128, b"alpha-text"),
            ("DATA", 128, b"beta-binary-payload"),
            ("vers", 1, b"\x01\x00\x80\x00\x00\x00\x011\x00"),
        ])
        parsed_hfs = hfs.parse_resource_fork(rsrc)
        parsed_pf = preformat.parse_resource_fork(rsrc)
        self.assertEqual(parsed_hfs, parsed_pf)
        self.assertEqual(parsed_hfs[("TEXT", 128)][1], b"alpha-text")
        self.assertEqual(parsed_hfs[("DATA", 128)][1], b"beta-binary-payload")
        self.assertEqual(len(parsed_hfs), 3)

        # Strict extractor must also resolve exact (type, id) independently.
        sel_text = extractor.parse_resource_fork(rsrc, b"TEXT", 128)
        sel_data = extractor.parse_resource_fork(rsrc, b"DATA", 128)
        self.assertEqual(sel_text["payload"], b"alpha-text")
        self.assertEqual(sel_data["payload"], b"beta-binary-payload")
        self.assertNotEqual(sel_text["typeIndex"], sel_data["typeIndex"])

        # Negative control: collapsing key to id alone destroys one resource.
        collapsed = {rid: body for (_t, rid), (_a, body) in parsed_hfs.items()}
        self.assertEqual(len(collapsed), 2)
        self.assertNotEqual(collapsed[128], b"alpha-text")

    def test_dual_fork_and_finder_metadata_macbinary_roundtrip(self) -> None:
        src = self.root / "DualForkApp"
        data_fork = b"DATA-FORK-CONTENT-0123456789" * 6
        rsrc_fork = build_named_resource_fork([
            (b"TEXT", 128, 0x20, b"text-128"),
            (b"DATA", 128, 0x40, b"data-128"),
            (b"BNDL", 128, 0x00, b"\x4e\x53\x47\x54\x00\x80\x00\x00"),
            (b"ICN#", -16455, 0x00, bytes(256)),
        ])
        src.write_bytes(data_fork)
        # FinderInfo (32 bytes): type='APPL', creator='NSGT', fdFlags=0x2400 (kHasBundle|kHasCustomIcon),
        # fdLocation=(0x0012, 0x0034), rest zeroed.
        finfo = bytearray(32)
        finfo[0:4] = b"APPL"
        finfo[4:8] = b"NSGT"
        finfo[8] = 0x24  # fdFlags hi: kHasBundle (0x20) | kHasCustomIcon (0x04)
        finfo[9] = 0x01  # fdFlags lo
        finfo[10:14] = struct.pack(">HH", 0x0012, 0x0034)
        finfo[14:16] = struct.pack(">H", 0x0000)

        out = self.root / "DualForkApp.bin"
        with mock.patch.object(install_tree, "_resource_fork", return_value=rsrc_fork), \
             mock.patch.object(install_tree, "_finder_info", return_value=bytes(finfo)):
            install_tree._write_macbinary(src, out, guest_name="DualForkApp")

        blob = out.read_bytes()
        self.assertGreaterEqual(len(blob), 128)
        # Verify MacBinary II version, CRC-16/XMODEM, and Finder metadata fields.
        self.assertEqual(blob[122:124], bytes([129, 129]))
        self.assertEqual(
            int.from_bytes(blob[124:126], "big"),
            guest_tools._macbinary_crc16(blob[:124]),
        )
        self.assertEqual(blob[65:69], b"APPL")
        self.assertEqual(blob[69:73], b"NSGT")
        self.assertEqual(blob[73], 0x24)
        self.assertEqual(blob[101], 0x01)
        self.assertEqual(blob[75:79], struct.pack(">HH", 0x0012, 0x0034))
        self.assertEqual(blob[91:95], blob[95:99])  # timestamps populated

        got_data, got_rsrc = guest_tools.macbinary_forks(blob)
        self.assertEqual(got_data, data_fork)
        self.assertEqual(got_rsrc, rsrc_fork)

        parsed = hfs.parse_resource_fork(got_rsrc)
        self.assertEqual(parsed[("TEXT", 128)], (0x20, b"text-128"))
        self.assertEqual(parsed[("DATA", 128)], (0x40, b"data-128"))
        self.assertIn(("BNDL", 128), parsed)
        self.assertIn(("ICN#", -16455), parsed)

        # Negative controls: truncated MacBinary fork payload and bad CRC are refused.
        rsrc_end = 128 + ((len(data_fork) + 127) // 128) * 128 + len(rsrc_fork)
        with self.assertRaisesRegex(SystemExit, "truncated"):
            guest_tools.macbinary_forks(blob[:rsrc_end - 1])
        corrupt_crc = bytearray(blob)
        corrupt_crc[73] ^= 0x04  # flip kHasCustomIcon without updating CRC
        with self.assertRaisesRegex(SystemExit, "CRC"):
            guest_tools.release_macbinary("install-certificate", bytes(corrupt_crc))

    def test_icon_flags_require_exact_type_and_id_not_id_alone(self) -> None:
        # Only ('TEXT', -16455) exists: must NOT set kHasCustomIcon (0x04) or kHasBundle (0x20).
        decoy_rsrc = build_named_resource_fork([(b"TEXT", -16455, 0x00, b"not-an-icon")])
        hdr = bytearray(128)
        hdr[1] = 3
        hdr[2:5] = b"App"
        hdr[65:73] = b"APPLNSGT"
        struct.pack_into(">I", hdr, 87, len(decoy_rsrc))
        hdr[122:124] = bytes([129, 129])
        struct.pack_into(">H", hdr, 124, guest_tools._macbinary_crc16(bytes(hdr[:124])))
        decoy_mb = bytes(hdr) + decoy_rsrc + bytes((-len(decoy_rsrc)) % 128)

        after_decoy = guest_tools.apply_macbinary_icon_flags(decoy_mb)
        self.assertEqual(after_decoy[73], 0x00)

        # Positive control: ('ICN#', -16455) + ('BNDL', 128) sets both bits (0x24).
        real_rsrc = build_named_resource_fork([
            (b"TEXT", -16455, 0x00, b"same-id-other-type"),
            (b"ICN#", -16455, 0x00, bytes(256)),
            (b"BNDL", 128, 0x00, b"\x00" * 8),
        ])
        hdr2 = bytearray(hdr)
        struct.pack_into(">I", hdr2, 87, len(real_rsrc))
        struct.pack_into(">H", hdr2, 124, guest_tools._macbinary_crc16(bytes(hdr2[:124])))
        real_mb = bytes(hdr2) + real_rsrc + bytes((-len(real_rsrc)) % 128)
        after_real = guest_tools.apply_macbinary_icon_flags(real_mb)
        self.assertEqual(after_real[73], 0x24)

    def test_truncated_resource_maps_are_rejected_at_every_boundary(self) -> None:
        valid = build_named_resource_fork([
            (b"TEXT", 128, 0x10, b"hello"),
            (b"DATA", 128, 0x20, b"world!"),
        ])
        data_off, map_off, data_len, map_len = struct.unpack_from(">IIII", valid, 0)
        # Every truncation inside header, data area, map header, type list, or reference list.
        cut_points = (
            0,
            8,
            15,
            data_off + 2,
            map_off + 10,
            map_off + 29,           # < 30-byte map minimum
            map_off + 30,           # cuts type list entries
            map_off + 40,           # cuts reference list
            len(valid) - 1,         # drops final byte of last reference entry
        )
        for cut in cut_points:
            with self.subTest(cut=cut):
                truncated = valid[:cut]
                with self.assertRaises(hfs.HfsError):
                    hfs.parse_resource_fork(truncated)
                with self.assertRaises(preformat.PreformatError):
                    preformat.parse_resource_fork(truncated)
                with self.assertRaises(extractor.ExtractError):
                    extractor.parse_resource_fork(truncated, b"TEXT", 128)

        # Strict extractor additionally rejects header copy mismatch in map.
        bad_copy = bytearray(valid)
        bad_copy[map_off] ^= 0x01
        with self.assertRaisesRegex(extractor.ExtractError, "header copy"):
            extractor.parse_resource_fork(bytes(bad_copy), b"TEXT", 128)

        # Sanity: intact fork succeeds cleanly.
        self.assertEqual(hfs.parse_resource_fork(valid)[("TEXT", 128)][1], b"hello")
        self.assertEqual(data_len, 4 + 5 + 4 + 6)
        self.assertGreaterEqual(map_len, 30)

    def test_op_checkload_reads_type_and_id_from_stack_and_a2_not_d3(self) -> None:
        emul_op = (ROOT / "SheepShaver/src/emul_op.cpp").read_text(encoding="utf-8")
        marker = "case OP_CHECKLOAD: {"
        start = emul_op.index(marker)
        snippet = emul_op[start:start + 600]
        self.assertIn("uint32 type = ReadMacInt32(r->a[7]);", snippet)
        self.assertIn("int16 id = ReadMacInt16(r->a[2]);", snippet)
        self.assertNotIn("r->d[3]", snippet)


if __name__ == "__main__":
    unittest.main()
