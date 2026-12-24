#!/usr/bin/env python3
import pathlib, subprocess, tempfile, unittest

HERE = pathlib.Path(__file__).parents[1]
SOURCE = (HERE / "qemu_oracle/qemu-gestalt-observer-plugin.c").read_text()
RIG = (HERE / "qemu_oracle/qemu-rig.sh").read_text()
STATE = (HERE / "qemu_oracle/qemu-final-selection-state.h").read_text()
ROM = (HERE / "qemu_oracle/qemu-final-selection-rom.h").read_text()

class FinalSelectionTest(unittest.TestCase):
    def test_state_fixture(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = pathlib.Path(tmp) / "qfs-test"
            subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                str(HERE / "tests/qemu-final-selection-state-test.c"), "-o", str(binary)], check=True, timeout=120)
            subprocess.run([str(binary)], check=True, timeout=30)

    def test_rom_fixture(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = pathlib.Path(tmp) / "qfs-rom-test"
            subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                str(HERE / "tests/qemu-final-selection-rom-test.c"), "-o", str(binary)], check=True, timeout=120)
            subprocess.run([str(binary)], check=True, timeout=30)

    def test_source_firewall(self):
        for needle in ('getenv("NS_QEMU_FINAL_SELECTION_RECEIPT")',
            '"qemu-final-selection-state.h"', 'g_selector0_bridge.generation',
            'g_selector0_bridge.stage < NS_QS0B_ENTRY',
            'g_selector0_bridge.stage >= NS_QS0B_DONE',
            'armed read-only cap=1',
            'qemu_plugin_translate_vaddr(addr, phys)',
            'qemu_plugin_read_memory_vaddr(addr, page, NS_QFS_ROM_PAGE)',
            'qfs_probe_first_page_read_failure(&read_failure)',
            'ns_qfs_probe_read_failure(probe, qfs_probe_vread, qfs_probe_hread',
            'qemu_plugin_read_memory_vaddr(addr, probe, bytes)',
            'qemu_plugin_read_memory_hwaddr(addr, probe, bytes)',
            'existing_vaddr4096=FAIL lengths=diagnostic-only admitted=0',
            '"rom-page-translation-unstable"', '"rom-page-read"',
            'qfs_verify_live_seam(NS_QFS_SEAM_ENTRY',
            'qfs_verify_live_seam(NS_QFS_SEAM_DECISION',
            'pc == g_final_selection.fast_target) path_seam = NS_QFS_SEAM_FAST_PATH',
            'pc == g_final_selection.full_target) path_seam = NS_QFS_SEAM_FULL_PATH',
            'qfs_verify_live_seam(path_seam, pc)',
            'qfs_verify_live_seam(NS_QFS_SEAM_CB',
            'qfs_verify_live_seam(NS_QFS_SEAM_MTSRR0',
            'qfs_verify_live_seam(NS_QFS_SEAM_MTSRR1',
            'qfs_verify_live_seam(NS_QFS_SEAM_RFI',
            'g_final_rom_plan.live_decision',
            'g_final_selection.status == NS_QFS_PASS',
            '"owner-ended-before-resume"',
            'read_long(pc', 'read_reg32(g_srr0', 'read_reg32(g_srr1',
            'getenv("NS_QEMU_RIG_SNAPSHOT_ON")', 'getenv("QEMU_DISK_IMAGE")',
            '"snapshot-source-provenance"', 'source_path_hash=%08x',
            '"rfi-spr-read"',
            'source=ROM-from-disk "', '"snapshot=on semantic-fields-only=1',
            'NOT-REACHED', 'PENDING', 'REJECT', 'UNAVAILABLE', 'PASS'):
            self.assertIn(needle, SOURCE)
        self.assertNotIn('qemu_plugin_write', SOURCE)
        self.assertEqual(SOURCE.count('ROM-READ-FAILURE-PROBE once=1'), 1)
        self.assertNotIn('0x00f24460', SOURCE)
        self.assertNotIn('ns_qfs_discovered(&g_final_selection, found_pc', SOURCE)
        self.assertIn('#define NS_QFS_CAP 1u', STATE)
        for needle in ('NS_QFS_SCAN_BYTES 0x600u', '0x7d9ef800u',
                       '0x7d5a03a6u', '0x7d7b03a6u', '0x4c000064u',
                       'NS_QFS_LIVE_ENTRY 0x00f18640u'):
            self.assertIn(needle, ROM)
        self.assertNotIn('pc - 0x460u', SOURCE)
        self.assertLess(SOURCE.index('qfs_verify_live_seam(NS_QFS_SEAM_RFI'),
                        SOURCE.index('read_reg32(g_srr0'))
        self.assertIn('if (!ok) return 0; /* page->len is unspecified on failure */', SOURCE)
        self.assertNotIn('!probe0 || probe0_len', SOURCE)
        callback_start = SOURCE.index('static void final_selection_exec_cb')
        callback = SOURCE[callback_start:
                          SOURCE.index('/* #1148 heap-diff step 2', callback_start)]
        self.assertLess(callback.index('g_final_selection.status == NS_QFS_PASS'),
                        callback.index('g_selector0_bridge.generation !='))
        rfi = callback[callback.index('if (pc == g_final_selection.rfi'):]
        self.assertIn('qfs_verify_live_seam(NS_QFS_SEAM_RFI', rfi)
        self.assertIn('NS_QFS_UNAVAILABLE,\n                          "rfi-spr-read"', rfi)
        self.assertIn('unset NS_QEMU_RIG_SNAPSHOT_ON', RIG)
        self.assertIn('export NS_QEMU_RIG_SNAPSHOT_ON=1', RIG)
        self.assertIn('snapshot=on', RIG)

if __name__ == "__main__": unittest.main()
