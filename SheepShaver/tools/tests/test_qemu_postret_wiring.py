#!/usr/bin/env python3
"""macOS oracle-plugin API-fixture gate; executes the real census wiring."""
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "macOS oracle plugin linker fixture")
class PostretWiringTest(unittest.TestCase):
    def run_fixture(self, filename, receipt, mutation=None):
        source = pathlib.Path(__file__).with_name(filename)
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "glib-2.0"], text=True, timeout=60))
        with tempfile.TemporaryDirectory() as tmp:
            binary = pathlib.Path(tmp) / "wiring"
            extra = []
            if mutation:
                old, new = mutation
                plugin = source.resolve().parents[1] / "qemu_oracle" / "qemu-gestalt-observer-plugin.c"
                body = plugin.read_text()
                self.assertEqual(body.count(old), 1)
                body = body.replace(old, new)
                body = re.sub(r'#include "([^"]+)"',
                              lambda m: '#include "' + str((plugin.parent / m[1]).resolve()) + '"', body)
                altered = pathlib.Path(tmp) / "plugin.c"
                altered.write_text(body)
                extra = [f'-DQEMU_OBSERVER_PLUGIN="{altered}"']
            subprocess.run(["cc", "-O2", "-Wl,-undefined,dynamic_lookup",
                            "-I/opt/homebrew/include", "-I", str(source.resolve().parents[1] / "qemu_oracle"),
                            *extra, str(source), *flags,
                            "-o", str(binary)], check=True, timeout=120)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            if mutation:
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("Assertion", result.stderr)
            else:
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(receipt, result.stdout)

    def test_unavailable_reads_cannot_manufacture_a_zero_answer(self):
        self.run_fixture("qemu-postret-wiring-test.c", "qemu-postret-wiring: PASS")

    def test_execution_map_retains_the_remaining_window(self):
        self.run_fixture("qemu-execution-map-wiring-test.c", "qemu-execution-map-wiring: PASS")

    def test_execution_map_binding_mutations_are_rejected(self):
        mutations = [
            ("native_callback_missing", "if(g_vmmap_enabled)\n        qemu_plugin_register_vcpu_insn_exec_cb(insn,vmmap_ppc_exec,", "if(0)\n        qemu_plugin_register_vcpu_insn_exec_cb(insn,vmmap_ppc_exec,"),
            ("raw_minus_two", "vmmap_observe(NS_EXEC_DR68K_RAW,r24,1,0);", "vmmap_observe(NS_EXEC_DR68K_RAW,r24-2,1,0);"),
            ("clock_every_callback", "g_vmmap_countdown[lane]=VMMAP_CLOCK_STRIDE;", "g_vmmap_countdown[lane]=1;"),
            ("continuation_cap_stops_map", "ns_exec_witness(&g_vmmap,lane);", "if(!ns_cont_collecting(&g_vmcont))return; ns_exec_witness(&g_vmmap,lane);"),
            ("blind_interval_keeps_anchor", "g_vmmap_pending=0;++g_vmmap_blind;", "++g_vmmap_blind;"),
        ]
        for name, old, new in mutations:
            with self.subTest(mutation=name):
                self.run_fixture("qemu-execution-map-wiring-test.c", "", (old, new))

    def test_continuation_validity_and_outer_read_losses(self):
        self.run_fixture("qemu-continuation-wiring-test.c", "qemu-continuation-wiring: PASS")


if __name__ == "__main__":
    unittest.main()
