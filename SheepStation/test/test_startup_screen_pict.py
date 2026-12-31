#!/usr/bin/env python3
"""Unit tests for SheepStation/tools/startup_screen_pict.py."""

from __future__ import annotations

import struct
import sys
import tempfile
import unittest
from pathlib import Path

from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "SheepStation" / "tools"
SHEEPLIB_PARENT = REPO_ROOT / "SheepShaver" / "tools"
for p in (str(TOOLS_DIR), str(SHEEPLIB_PARENT)):
    if p not in sys.path:
        sys.path.insert(0, p)

import startup_screen_pict as ssp  # noqa: E402
from sheeplib import hfs  # noqa: E402


ASSET_PNG = REPO_ROOT / "SheepStation" / "assets" / "os93-beta1-startup-screen.png"


class StartupScreenPictTests(unittest.TestCase):
    def test_asset_png_exists_and_is_384x320_clean(self) -> None:
        self.assertTrue(ASSET_PNG.is_file(), f"missing asset {ASSET_PNG}")
        with Image.open(ASSET_PNG) as im:
            self.assertEqual(im.format, "PNG")
            self.assertEqual(im.size, (384, 320))
            self.assertIn(im.mode, ("RGB", "RGBA"))
            self.assertEqual(list(im.info.keys()), [])

    def test_packbits_roundtrip_edge_cases(self) -> None:
        cases = [
            b"",
            b"A",
            b"AB",
            b"AA",
            b"AAA",
            b"A" * 128,
            b"A" * 129,
            b"A" * 300,
            bytes(range(256)),
            bytes([i % 251 for i in range(2560)]),
            b"\x00\x00\x01\x02\x02\x02\x03\x04\x04\x05" * 20,
        ]
        for raw in cases:
            cmp_bytes = ssp.packbits_compress(raw)
            dec = ssp.packbits_decompress(cmp_bytes, len(raw))
            self.assertEqual(dec, raw)

    def test_pict_v2_and_resource_fork_roundtrip_against_asset(self) -> None:
        df, rf = ssp.build_startup_screen_forks(ASSET_PNG)
        self.assertEqual(df, b"")

        # Parse Resource Manager fork via sheeplib.hfs.parse_resource_fork
        data_off, map_off, data_len, map_len = struct.unpack_from(">IIII", rf, 0)
        self.assertEqual(data_off, 256)
        self.assertEqual(map_len, 50)
        self.assertEqual(map_off, data_off + data_len)
        parsed = hfs.parse_resource_fork(rf)
        self.assertEqual(list(parsed.keys()), [("PICT", 0)])
        attrs, pict_bytes = parsed[("PICT", 0)]
        self.assertEqual(attrs, 0)
        self.assertEqual(data_len, 4 + len(pict_bytes))

        # Verify picSize, word alignment, and pixel equality
        pic_size = struct.unpack_from(">H", pict_bytes, 0)[0]
        self.assertEqual(pic_size, min(len(pict_bytes), 0xFFFF))
        self.assertEqual(len(pict_bytes) & 1, 0, "PICT v2 payload must end word-aligned")
        self.assertEqual(struct.unpack_from(">H", pict_bytes, len(pict_bytes) - 2)[0], 0x00FF)

        w, h, decoded_rgba = ssp.decode_pict_v2(pict_bytes)
        self.assertEqual((w, h), (384, 320))
        _, _, expected_rgba = ssp.load_image_rgba(ASSET_PNG)
        self.assertEqual(decoded_rgba, expected_rgba)

    def test_load_image_rgba_strips_non_opaque_alpha_without_resize(self) -> None:
        with tempfile.TemporaryDirectory(prefix="ss-pict-alpha-") as tmp:
            img_path = Path(tmp) / "semi.png"
            im = Image.new("RGBA", (384, 320), (12, 34, 56, 128))
            im.save(img_path)
            w, h, rgba = ssp.load_image_rgba(img_path, allow_resize=False)
            self.assertEqual((w, h), (384, 320))
            self.assertEqual(len(rgba), 384 * 320 * 4)
            # Every alpha byte must be normalized to 0xFF.
            self.assertEqual(rgba[3::4], b"\xff" * (384 * 320))

    def test_odd_pixdata_is_word_aligned_before_end_of_picture(self) -> None:
        # Case A (1-byte scanline length prefix): 2x1 solid color compresses to 8 bytes + 1 byte len = 9 bytes (odd)
        rgba_2x1 = bytes([10, 20, 30, 255] * 2)
        pict_2x1 = ssp.encode_pict_v2_from_rgba(rgba_2x1, width=2, height=1)
        # Fixed header up to pixData is 10 + 4 + 26 + 2 + 12 + 2 + 50 + 18 = 124 bytes (even).
        pixdata_with_pad_2x1 = pict_2x1[124:-2]
        self.assertEqual(len(pixdata_with_pad_2x1), 10)
        self.assertEqual(pixdata_with_pad_2x1[-1], 0x00)
        self.assertEqual(len(pict_2x1) & 1, 0)
        self.assertEqual(struct.unpack_from(">H", pict_2x1, len(pict_2x1) - 2)[0], 0x00FF)
        self.assertEqual(ssp.decode_pict_v2(pict_2x1), (2, 1, rgba_2x1))

        # Case B (2-byte scanline length prefix): 640x1 with 2 distinct prefix pixels + 638 constant pixels
        # gives 10 + 13 + 13 + 13 = 49 compressed bytes + 2 byte len = 51 bytes (odd).
        rgba_640x1 = (
            bytes([10, 20, 30, 255, 11, 21, 31, 255])
            + bytes([40, 50, 60, 255] * 638)
        )
        pict_640x1 = ssp.encode_pict_v2_from_rgba(rgba_640x1, width=640, height=1)
        pixdata_with_pad_640x1 = pict_640x1[124:-2]
        self.assertEqual(len(pixdata_with_pad_640x1), 52)
        self.assertEqual(pixdata_with_pad_640x1[-1], 0x00)
        self.assertEqual(len(pict_640x1) & 1, 0)
        self.assertEqual(struct.unpack_from(">H", pict_640x1, len(pict_640x1) - 2)[0], 0x00FF)
        self.assertEqual(ssp.decode_pict_v2(pict_640x1), (640, 1, rgba_640x1))

    def test_deterministic_outputs_and_macbinary_ii(self) -> None:
        p1 = ssp.build_startup_screen_payload(ASSET_PNG)
        p2 = ssp.build_startup_screen_payload(ASSET_PNG)
        self.assertEqual(p1["data_fork"], b"")
        self.assertEqual(p1["resource_fork_sha256"], p2["resource_fork_sha256"])

        with tempfile.TemporaryDirectory(prefix="ss-pict-test-") as tmp:
            tmp_dir = Path(tmp)
            mb_path = tmp_dir / "StartupScreen.bin"
            rsrc_path = tmp_dir / "StartupScreen.rsrc"
            pict_path = tmp_dir / "StartupScreen.pict"

            rc = ssp.main([
                "--input", str(ASSET_PNG),
                "--output-bin", str(mb_path),
                "--output-rsrc", str(rsrc_path),
                "--output-pict", str(pict_path),
            ])
            self.assertEqual(rc, 0)

            mb = mb_path.read_bytes()
            self.assertEqual(mb[1], len("StartupScreen"))
            self.assertEqual(mb[2 : 2 + mb[1]], b"StartupScreen")
            self.assertEqual(mb[65:69], b"PICT")
            self.assertEqual(mb[69:73], b"ttxt")
            self.assertEqual(struct.unpack_from(">II", mb, 83), (0, len(p1["resource_fork"])))
            expected_crc = ssp._macbinary_crc16(mb[:124])
            self.assertEqual(struct.unpack_from(">H", mb, 124)[0], expected_crc)

            rsrc = rsrc_path.read_bytes()
            self.assertEqual(rsrc, p1["resource_fork"])
            self.assertEqual(mb[128 : 128 + len(rsrc)], rsrc)

            pict_file = pict_path.read_bytes()
            self.assertEqual(pict_file[:512], bytes(512))
            parsed = hfs.parse_resource_fork(rsrc)
            self.assertEqual(pict_file[512:], parsed[("PICT", 0)][1])

    def test_rejects_wrong_dimensions_without_resize_flag(self) -> None:
        with tempfile.TemporaryDirectory(prefix="ss-pict-dim-") as tmp:
            small = Path(tmp) / "small.png"
            Image.new("RGB", (320, 240), (12, 34, 56)).save(small)
            with self.assertRaises(ValueError):
                ssp.build_startup_screen_forks(small, allow_resize=False)
            df, rf = ssp.build_startup_screen_forks(small, allow_resize=True)
            self.assertEqual(df, b"")
            _, pict = hfs.parse_resource_fork(rf)[("PICT", 0)]
            self.assertEqual(ssp.decode_pict_v2(pict)[:2], (384, 320))


if __name__ == "__main__":
    unittest.main()
