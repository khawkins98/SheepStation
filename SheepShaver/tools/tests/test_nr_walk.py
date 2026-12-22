#!/usr/bin/env python3
"""Synthetic-fixture tests for ss-nr-walk.py (no boot dependency).

Run: python3 SheepShaver/tools/test_nr_walk.py
"""

import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest


HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(HERE, "diagnostics/ss-nr-walk.py")


def _load_tool():
    spec = importlib.util.spec_from_file_location("ss_nr_walk", TOOL)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


nr_walk = _load_tool()
BASE = 0x12000000


def _put_name(data, offset, name):
    encoded = name.encode("ascii") + b"\0"
    data[offset:offset + len(encoded)] = encoded


def synthetic_dump():
    data = bytearray(0x400)

    display = 0x40
    data[display:display + 4] = b"EMDN"
    _put_name(data, display + 0x20, "display@e")

    offscreen = 0x100
    data[offscreen:offscreen + 4] = b"EMDN"
    _put_name(data, offscreen + 0x20, "offscreen-display")

    reg = 0x180
    data[reg:reg + 4] = b"EMPN"
    struct.pack_into(">I", data, reg + 0x08, BASE + display)
    struct.pack_into(">I", data, reg + 0x10, 8)
    struct.pack_into(">I", data, reg + 0x14, BASE + 0x300)
    _put_name(data, reg + 0x18, "reg")
    data[0x300:0x308] = bytes.fromhex("81000000 01000000")

    truncated = 0x1e0
    data[truncated:truncated + 4] = b"EMPN"
    struct.pack_into(">I", data, truncated + 0x08, BASE + display)
    struct.pack_into(">I", data, truncated + 0x10, 16)
    struct.pack_into(">I", data, truncated + 0x14, BASE + 0x3f8)
    _put_name(data, truncated + 0x18, "tail")
    data[0x3f8:0x400] = b"ABCDEFGH"

    external = 0x240
    data[external:external + 4] = b"EMPN"
    struct.pack_into(">I", data, external + 0x08, BASE + display)
    struct.pack_into(">I", data, external + 0x10, 4)
    struct.pack_into(">I", data, external + 0x14, BASE + 0x500)
    _put_name(data, external + 0x18, "external")

    unrelated = 0x2a0
    data[unrelated:unrelated + 4] = b"EMPN"
    struct.pack_into(">I", data, unrelated + 0x08, BASE + offscreen)
    struct.pack_into(">I", data, unrelated + 0x10, 0)
    struct.pack_into(">I", data, unrelated + 0x14, 0)
    _put_name(data, unrelated + 0x18, "name")

    # A truncated magic candidate must not crash or become a valid record.
    data[-4:] = b"EMDN"
    return bytes(data)


class ParserTests(unittest.TestCase):
    def test_scans_entries_and_groups_properties_by_owner(self):
        ram_dump = nr_walk.RamDump(synthetic_dump(), BASE)
        entries = nr_walk.find_entries(ram_dump)
        self.assertEqual(
            [(entry["address"], entry["name"]) for entry in entries],
            [
                (BASE + 0x40, "display@e"),
                (BASE + 0x100, "offscreen-display"),
            ],
        )

        props = nr_walk.find_properties(
            ram_dump, [entry["address"] for entry in entries])
        self.assertEqual(
            [prop["name"] for prop in props[BASE + 0x40]],
            ["reg", "tail", "external"],
        )
        self.assertEqual(
            [prop["name"] for prop in props[BASE + 0x100]], ["name"])

    def test_preview_reports_truncated_and_outside_values(self):
        ram_dump = nr_walk.RamDump(synthetic_dump(), BASE)
        self.assertIn(
            "[value exceeds dump]",
            nr_walk.format_preview(ram_dump, 16, BASE + 0x3f8, 32),
        )
        self.assertEqual(
            nr_walk.format_preview(ram_dump, 4, BASE + 0x500, 32),
            "<pointer outside dump>",
        )


class CliTests(unittest.TestCase):
    def test_configurable_base_filter_and_property_output(self):
        with tempfile.NamedTemporaryFile() as fixture:
            fixture.write(synthetic_dump())
            fixture.flush()
            result = subprocess.run(
                [
                    sys.executable,
                    TOOL,
                    fixture.name,
                    "--guest-base", hex(BASE),
                    "--name", "DISPLAY@E",
                    "--preview-bytes", "8",
                ],
                capture_output=True,
                text=True,
                timeout=10,
            )
        self.assertEqual(
            result.returncode, 0,
            "stdout:\n{}\nstderr:\n{}".format(result.stdout, result.stderr),
        )
        self.assertIn("guest_base=0x12000000", result.stdout)
        self.assertIn("emdn=2 matched=1", result.stdout)
        self.assertIn("EMDN 0x12000040 name='display@e'", result.stdout)
        self.assertNotIn("offscreen-display", result.stdout)
        self.assertIn(
            "name='reg' size=8 value_ptr=0x12000300 "
            "preview=hex=[81 00 00 00 01 00 00 00]",
            result.stdout,
        )
        self.assertIn("name='tail' size=16 value_ptr=0x120003f8", result.stdout)
        self.assertIn("[value exceeds dump]", result.stdout)
        self.assertIn("name='external' size=4 value_ptr=0x12000500", result.stdout)
        self.assertIn("<pointer outside dump>", result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
