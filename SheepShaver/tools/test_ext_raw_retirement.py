#!/usr/bin/env python3
"""Source firewall for retired raw EXT context diagnostics."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]


class ExtRawRetirementTests(unittest.TestCase):
    def test_retired_classifiers_and_pokes_do_not_return_to_live_sources(self):
        paths = (
            ROOT / "src/kpx_cpu/sheepshaver_glue.cpp",
            ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp",
            ROOT / "tools/s4-cgrp-experiment.sh",
            ROOT / "tools/s4-chain-probe.py",
        )
        live = "\n".join(path.read_text(errors="replace") for path in paths)
        for retired in (
            "NS_CR2_FORCE",
            "NS_M18_EXT_CTX_DIAG",
            "NS_M18_EXT_DR_CTX_ARENA_ONLY",
            "NS_M18_EXT_REG_AUDIT",
            "ns_pc_is_dr_ctx",
            "ns_ext_regs_audit_at_rfi",
            "g_ext_audit_saved_regs",
        ):
            with self.subTest(retired=retired):
                self.assertNotIn(retired, live)

    def test_typed_ext_receipt_and_exact_rfi_publication_remain(self):
        glue = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text(
            errors="replace"
        )
        execute = (
            ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp"
        ).read_text(errors="replace")
        self.assertIn("HostExtInputReceipt host_input", glue)
        self.assertIn("exc_host_irq_consume(host_input, pic_pending);", glue)
        self.assertIn("ns_ext_eoi_rfi_stage", execute)
        self.assertIn("ns_m18_ipl_mirror_ext_rfi", execute)
        self.assertIn("ns_m18_swi_mailbox_deliver", execute)


if __name__ == "__main__":
    unittest.main()
