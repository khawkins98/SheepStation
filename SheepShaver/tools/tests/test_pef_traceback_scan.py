#!/usr/bin/env python3
"""Unit tests for offline PowerPC PEF / RAM-dump traceback-table scanner."""

from __future__ import annotations

import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
for _sub in (TOOLS, TOOLS / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import pef_traceback_scan as pts  # noqa: E402


def _make_ppc_func(
    name: str,
    code_words: int = 8,
    *,
    lang: int = 0,
    parminfo: int | None = None,
    int_hndl: bool = False,
    ctl_words: list[int] | None = None,
    has_tboff: bool = True,
    name_present: bool = True,
) -> bytes:
    code = b"\x60\x00\x00\x00" * code_words  # PPC nop filler
    tb_offset = len(code)

    f1 = 0x20 if has_tboff else 0
    if ctl_words is not None:
        f1 |= 0x08
    f2 = 0x40 if name_present else 0
    if int_hndl:
        f2 |= 0x80
    fixed_parms = 1 if parminfo is not None else 0

    out = bytearray(code)
    out += b"\x00\x00\x00\x00"
    out += bytes([0, lang, f1, f2, 0, 0, fixed_parms, 0])
    if parminfo is not None:
        out += struct.pack(">I", parminfo)
    if has_tboff:
        out += struct.pack(">I", tb_offset)
    if int_hndl:
        out += struct.pack(">I", 0xDEADBEEF)
    if ctl_words is not None:
        out += struct.pack(">I", len(ctl_words))
        for w in ctl_words:
            out += struct.pack(">I", w)
    if name_present:
        raw_name = name.encode("ascii")
        out += struct.pack(">H", len(raw_name)) + raw_name
    while len(out) % 4:
        out += b"\x00"
    return bytes(out)


def _make_pef(sections: list[tuple[int, int, bytes]]) -> bytes:
    """Build a synthetic Joy!peffpwpc PEF container from (kind, default_addr, payload)."""
    nsec = len(sections)
    data_offset = pts.PEF_HEADER_SIZE + nsec * pts.PEF_SECTION_HEADER_SIZE
    hdr = bytearray(pts.PEF_HEADER_SIZE)
    hdr[0:4] = b"Joy!"
    hdr[4:8] = b"peff"
    hdr[8:12] = b"pwpc"
    struct.pack_into(">I", hdr, 12, 1)  # formatVersion
    struct.pack_into(">H", hdr, 32, nsec)
    struct.pack_into(">H", hdr, 34, nsec)

    sec_hdrs = bytearray()
    body = bytearray()
    for kind, default_addr, payload in sections:
        off = data_offset + len(body)
        sh = bytearray(pts.PEF_SECTION_HEADER_SIZE)
        struct.pack_into(">iIIIII", sh, 0, -1, default_addr, len(payload), len(payload), len(payload), off)
        sh[24] = kind
        sec_hdrs += sh
        body += payload
    return bytes(hdr) + bytes(sec_hdrs) + bytes(body)


class PefTracebackScanTests(unittest.TestCase):
    def test_pef_container_recovers_named_functions_across_variants(self):
        fn1 = _make_ppc_func("InitAudioBridge", code_words=6, lang=0)
        fn2 = _make_ppc_func(
            "DispatchIrpPacket",
            code_words=10,
            lang=9,
            parminfo=0x80000000,
            int_hndl=True,
            ctl_words=[0x10, 0x20],
        )
        # Non-printable garbage name should be ignored, not recovered.
        bad_tail = b"\x00\x00\x00\x00\x00\x00\x20\x40\x00\x00\x00\x00\x00\x00\x00\x04\x00\x04\xff\xfe\x00\x01"
        code_sec = fn1 + fn2 + bad_tail
        pef = _make_pef([
            (1, 0x20000000, b"data-section-not-scanned\x00\x00\x00\x00"),
            (0, 0x10000000, code_sec),
        ])

        mode, sections, funcs = pts.scan_bytes(pef)
        self.assertEqual(mode, "pef")
        self.assertEqual(len(sections), 1)
        self.assertEqual([f.name for f in funcs], ["InitAudioBridge", "DispatchIrpPacket"])
        self.assertEqual(funcs[0].func_offset, 0)
        self.assertEqual(funcs[0].virtual_addr, 0x10000000)
        self.assertEqual(funcs[1].func_offset, len(fn1))
        self.assertEqual(funcs[1].virtual_addr, 0x10000000 + len(fn1))
        self.assertEqual(funcs[1].lang_name, "C++")

    def test_raw_ram_dump_and_address_lookup(self):
        prefix = b"\x00" * 64
        fn_a = _make_ppc_func("SysErrorHook", code_words=12, lang=0)
        fn_b = _make_ppc_func("VblInterruptHandler", code_words=8, lang=15)
        ram_dump = prefix + fn_a + fn_b

        base = 0x00400000
        mode, _sections, funcs = pts.scan_bytes(ram_dump, mode="raw", base_addr=base)
        self.assertEqual(mode, "raw")
        self.assertEqual([f.name for f in funcs], ["SysErrorHook", "VblInterruptHandler"])

        # PC inside SysErrorHook (+0x14) resolves accurately.
        pc_a = base + len(prefix) + 0x14
        hit = pts.lookup_address(funcs, pc_a)
        self.assertIsNotNone(hit)
        self.assertEqual(hit[0].name, "SysErrorHook")
        self.assertEqual(hit[1], 0x14)

        # PC inside traceback table bytes (after function code) does not falsely match.
        self.assertIsNone(pts.lookup_address(funcs, base + len(prefix) + 12 * 4))

    def test_cli_json_and_invalid_pef_rejection(self):
        with tempfile.TemporaryDirectory() as d:
            tmp = Path(d)
            pef_path = tmp / "sample.pef"
            out_json = tmp / "out.json"
            pef_path.write_bytes(_make_pef([(0, 0x00100000, _make_ppc_func("SampleMain"))]))

            rc = pts.main([str(pef_path), "--json", str(out_json)])
            self.assertEqual(rc, 0)
            parsed = json.loads(out_json.read_text())
            self.assertEqual(parsed["mode"], "pef")
            self.assertEqual([f["name"] for f in parsed["functions"]], ["SampleMain"])

            bad_pef = tmp / "bad.pef"
            bad_pef.write_bytes(b"Joy!peffpwpc" + b"\x00" * 30)
            self.assertEqual(pts.main([str(bad_pef), "--mode", "pef"]), 2)


if __name__ == "__main__":
    unittest.main()
