#!/usr/bin/env python3
"""Focused source contract for the copied-NK VM page-coordinate adapter."""

import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
GLUE = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()
PATCHES = (ROOT / "src/rom_patches.cpp").read_text()
OPS = (ROOT / "src/include/emul_op.h").read_text()


class VmPageCoordContract(unittest.TestCase):
    def test_exact_copied_nk_preimage_and_unique_match(self):
        self.assertIn("0x812106acu", GLUE)
        self.assertIn("const uint32 consumer = site + 16u;", GLUE)
        self.assertIn("const uint32 lookup_first = site + 44u;", GLUE)
        self.assertIn("const uint32 lookup_second = site + 60u;", GLUE)
        self.assertIn("for (unsigned i = 0; i < 17; ++i)", GLUE)
        self.assertIn("RomCompatRelocatedV2PRecipe", GLUE)

    def test_original_load_and_only_transient_end_page_are_adapted(self):
        self.assertIn("const uint32 count = vm_read_memory_4(kdp + 0x6acu);", GLUE)
        self.assertIn("gpr(9) = count;", GLUE)
        self.assertIn("gpr(8) = before - (RAMBase >> 12);", GLUE)
        self.assertNotIn("WriteMacInt32(kdp + 0x6ac", GLUE)

    def test_lookup_coordinates_are_selector_local(self):
        self.assertIn("PPC_OP_NW_VM_LOOKUP_COORD = 59", OPS)
        self.assertIn("const uint32 shifted = gpr(5) >> 12;", GLUE)
        self.assertIn("gpr(7) = shifted - (RAMBase >> 12);", GLUE)
        self.assertEqual(GLUE.count("PPC_OP_NW_VM_LOOKUP_COORD + 3u"), 2)

    def test_descriptor_array_offset_is_selector_local(self):
        self.assertIn("PPC_OP_NW_VM_ARRAY_COORD = 58", OPS)
        self.assertIn("const uint32 shifted = gpr(5) >> 10;", GLUE)
        self.assertIn("gpr(7) = shifted - (RAMBase >> 10);", GLUE)
        self.assertIn("0x54a7b2beu", GLUE)

    def test_selector17_page_argument_is_normalized_at_typed_consumer(self):
        self.assertIn("PPC_OP_NW_VM_SELECTOR17_COORD = 57", OPS)
        self.assertIn("const uint32 selector17_decoded = 0x00318f60u;", GLUE)
        self.assertIn("0x40860004u", GLUE)
        self.assertIn("0x48000a99u", GLUE)
        self.assertIn("gpr(4) = page - page_base;", GLUE)
        self.assertIn(
            "POWERPC_EMUL_OP | (PPC_OP_NW_VM_SELECTOR17_COORD + 3u)", GLUE
        )

    def test_selector_is_append_only_and_ppc_only(self):
        self.assertIn("PPC_OP_NW_VM_PAGE_COORD = 60", OPS)
        self.assertNotIn("OP_NW_VM_PAGE_COORD,", OPS)
        self.assertIn("POWERPC_EMUL_OP | (PPC_OP_NW_VM_PAGE_COORD + 3u)", GLUE)

    def test_shadow_publication_replaces_exact_original_store_fail_closed(self):
        self.assertIn("PPC_OP_NW_VM_SHADOW_PUBLISH = 56", OPS)
        self.assertIn("const uint32 shadow_publish = site + 52u;", GLUE)
        self.assertIn("0x912106b0u", GLUE)
        self.assertIn("vm_write_memory_4(gpr(1) + 0x6b0u, gpr(9));", GLUE)
        self.assertIn("gpr(6) == 0x100u", GLUE)
        self.assertIn("gpr(9) - gpr(5) == 0x4000u", GLUE)
        self.assertIn("abort(); // continuing would let physical", GLUE)

    def test_phys_zero_keeps_shadow_but_skips_only_coordinate_adapters(self):
        function = GLUE.split("static void ns_m18_patch_vm_page_coord(void)", 1)[1]
        function = function.split("/* FE1F-service-surface", 1)[0]
        self.assertIn(
            "const bool needs_coordinate_adapters = RAMBase != 0;", function
        )
        conditional = function.index("if (needs_coordinate_adapters) {")
        shadow = function.index("WriteMacInt32(shadow_publish")
        self.assertLess(conditional, shadow)
        adapter_region = function[conditional:shadow]
        for selector in (
            "PPC_OP_NW_VM_PAGE_COORD",
            "PPC_OP_NW_VM_LOOKUP_COORD",
            "PPC_OP_NW_VM_ARRAY_COORD",
            "PPC_OP_NW_VM_SELECTOR17_COORD",
        ):
            self.assertIn(selector, adapter_region)
        self.assertNotIn("PPC_OP_NW_VM_SHADOW_PUBLISH", adapter_region)
        self.assertIn(
            "PPC_OP_NW_VM_SHADOW_PUBLISH", function[shadow:]
        )

    def test_provider_page_adapter_is_installed_from_live_service_table(self):
        self.assertIn("ReadMacInt32(0x0cf0u)", GLUE)
        self.assertIn("ReadMacInt32(services + 0x4cu)", GLUE)
        self.assertIn("const uint32 extent = 0x600u;", GLUE)
        self.assertIn("int64(q) + 4 + disp", GLUE)
        self.assertIn("WriteMacInt16(match, M68K_EMUL_OP_FIX_MEMTOP);", GLUE)
        self.assertIn("ns_nw_vm_provider_page_arm(match + 2u);", GLUE)
        self.assertIn("!ns_nw_vm_provider_page_install()", GLUE)


if __name__ == "__main__":
    unittest.main()
