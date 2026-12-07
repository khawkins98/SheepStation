"""test_chrp_client_msr.py -- #2927: the Trampoline entry MSR stays tied to the oracle.

The CHRP launch seam (sheepshaver_glue.cpp) enters the Mac OS ROM's Trampoline with
MSR=0x00002030 -- the MSR QEMU/OpenBIOS enters this client with, recorded in the banked
oracle JSON -- instead of the cold init_registers() value 0xf072, whose PR=1 made the whole
firmware-client phase run privileged instructions in problem state. Only Trampoline
identities whose image was checked (v02.28, v02.27, and v02.24, whose ELF is byte-identical
to v02.27's) get it; others keep 0xf072. This test fails if the source constant, the existing
BAT-publish constant and the oracle disagree, if the identity gate widens, or if the
NS_CHRP_CLIENT_MSR=0 rollback disappears.

Source text only. The runtime witness is the [CHRP-CLIENT-MSR] boot line (armed/cold with
the identity); there is no offline harness for the launch seam, which runs inside
init_emul_ppc() after the Trampoline loader places a real ROM image.
"""

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GLUE = ROOT / "src" / "kpx_cpu" / "sheepshaver_glue.cpp"
ORACLE = ROOT / "tools" / "oracle-corpus" / "qemu-chrp-entry-901.json"


class ChrpClientMsr(unittest.TestCase):
    def setUp(self):
        self.src = GLUE.read_text(errors="replace")

    def test_entry_constant_matches_oracle(self):
        oracle = json.loads(ORACLE.read_text())
        want = int(oracle["cpu_state_at_breakpoint"]["msr"], 16)
        self.assertEqual(oracle["target"]["entry_pc"], "0x0020f078")
        m = re.search(r"kChrpClientEntryMsr\s*=\s*(0x[0-9a-fA-F]+)u", self.src)
        self.assertIsNotNone(m, "kChrpClientEntryMsr constant not found")
        self.assertEqual(int(m.group(1), 16), want)
        # Supervisor, interrupts off: the two properties the fix exists for.
        self.assertEqual(want & 0x4000, 0, "PR must be clear")
        self.assertEqual(want & 0x8000, 0, "EE must be clear")

    def test_agrees_with_bat_publish_value(self):
        m = re.search(r"kTrampLaunchMsr\s*=\s*(0x[0-9a-fA-F]+)u", self.src)
        self.assertIsNotNone(m)
        n = re.search(r"kChrpClientEntryMsr\s*=\s*(0x[0-9a-fA-F]+)u", self.src)
        self.assertEqual(int(m.group(1), 16), int(n.group(1), 16))

    def test_identity_gate_is_the_checked_three(self):
        block = self.src[self.src.index("kChrpClientEntryMsr = "):]
        block = block[:block.index("[CHRP-CLIENT-MSR]")]
        gated = sorted(set(re.findall(r"TrampolineLoaderActiveRomIsExact(V\d+)\(\)", block)))
        self.assertEqual(gated, ["V0224", "V0227", "V0228"])
        self.assertIn("const bool armed = !legacy && identity != NULL;", block)
        self.assertIn("if (armed)\n\t\t\t\t\tppc_cpu->set_msr_architectural(kChrpClientEntryMsr);", block)

    def test_rollback_switch_present(self):
        self.assertIn('getenv("NS_CHRP_CLIENT_MSR")', self.src)
        self.assertIn("[CHRP-CLIENT-MSR]", self.src)


if __name__ == "__main__":
    unittest.main()
