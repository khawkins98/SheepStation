#!/usr/bin/env python3
"""Offline guards for sealed ROM-family runtime authority.

The ROM patcher is a monolithic startup transaction and intentionally exposes
no test setter.  These checks pin the non-forging publication order without
adding a production back door merely to drive a unit test.
"""

import re
import unittest
from pathlib import Path

from source_audit import SourceAuditCase, read_source


ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "SheepShaver/src/rom_patches.cpp"
HEADER = ROOT / "SheepShaver/src/include/rom_patches.h"


class RomCompatRuntimeAuthorityCase(SourceAuditCase):
    @classmethod
    def setUpClass(cls):
        cls.source = read_source(SOURCE)
        cls.header = read_source(HEADER)

    def test_v0227_query_requires_committed_contract(self):
        self.assertIn("extern bool RomCompatIsV0227(void);", self.header)
        match = re.search(
            r"bool RomCompatIsV0227\(void\)\s*\{(?P<body>.*?)\n\}",
            self.source,
            re.DOTALL,
        )
        self.assertIsNotNone(match, "missing v02.27 runtime query")
        body = match.group("body")
        self.assertIn("g_rom_compat_runtime.committed", body)
        self.assertIn("g_rom_compat_runtime.is_v0227", body)
        self.assertNotIn("TrampolineLoaderActiveRomIsExactV0227", body)

        self.assertIn("extern bool RomCompatIsV0228(void);", self.header)
        v28 = re.search(
            r"bool RomCompatIsV0228\(void\)\s*\{(?P<body>.*?)\n\}",
            self.source,
            re.DOTALL,
        )
        self.assertIsNotNone(v28, "missing v02.28 runtime query")
        self.assertIn("g_rom_compat_runtime.committed", v28.group("body"))
        self.assertIn("g_rom_compat_runtime.is_v0228", v28.group("body"))

    def test_every_patch_attempt_clears_authority_before_first_refusal(self):
        start = self.source.index("bool PatchROM(void)")
        body = self.source[start:]
        reset = body.index("g_rom_compat_runtime = RomCompatRuntimeContract{")
        first_input = body.index('getenv("NS_NW_RETAIN_SCSI_VAR2")')
        first_refusal = body.index("return false;")
        self.assertLess(reset, first_input)
        self.assertLess(reset, first_refusal)
        reset_literal = body[reset:first_input]
        self.assertRegex(
            reset_literal,
            r"RomCompatRuntimeContract\s*\{\s*false,\s*false,\s*false,\s*false,\s*0,\s*0\s*\}",
        )

    def test_v0227_is_minted_only_at_successful_sealed_publication(self):
        cutover = self.source.index("if (sealed_cutover_requested) {")
        parity = self.source.index("/*\n\t * #391 Slice 8", cutover)
        body = self.source[cutover:parity]
        runtime_readback = body.index(
            "private_result.runtime_manifest().matches(production_runtime)"
        )
        identity_input = body.index("TrampolineLoaderActiveRomIsExactV0227()")
        sealed_contract = body.index(
            "const RomCompatRuntimeContract sealed_runtime_contract"
        )
        publication = body.index(
            "g_rom_compat_runtime = sealed_runtime_contract;"
        )
        self.assertLess(runtime_readback, identity_input)
        self.assertLess(identity_input, sealed_contract)
        self.assertLess(sealed_contract, publication)
        self.assertIn(
            "true, sealed_is_v0213, sealed_is_v0227, sealed_is_v0228, sealed_capabilities",
            body[sealed_contract:publication],
        )
        self.assertNotIn("return false;", body[publication:])

        # The early exact-row query is input at this one publication site only;
        # no family string, PC, header word, or second assignment may mint it.
        self.assertEqual(
            self.source.count("TrampolineLoaderActiveRomIsExactV0227()"), 1
        )
        self.assertEqual(self.source.count("sealed_is_v0227"), 2)
        self.assertEqual(
            self.source.count("g_rom_compat_runtime = sealed_runtime_contract;"), 1
        )


if __name__ == "__main__":
    unittest.main()
