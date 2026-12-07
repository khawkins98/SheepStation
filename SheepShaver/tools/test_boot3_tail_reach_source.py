"""Source-contract tests for the bounded Boot3 tail reach observer."""

import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
HEADER = (ROOT / "src/kpx_cpu/src/cpu/ppc/boot3_tail_reach.h").read_text()


class Boot3TailReachContract(unittest.TestCase):
    def test_default_off_and_present_at_both_dispatch_seams(self):
        self.assertIn('getenv("NS_M18_BOOT3_TAIL_REACH")', SOURCE)
        self.assertEqual(SOURCE.count("ns_m18_boot3_tail_reach_check(regs_ptr(),"), 3)

    def test_content_authenticates_and_reports_all_four_stages(self):
        self.assertIn("NsBoot3TailSignatureMatches", SOURCE)
        self.assertIn("(uint16_t)r->gpr[27] != prefetched", SOURCE)
        for stage in ("CLEAR", "GETVOL", "PRE-STORE", "POST-STORE"):
            self.assertIn(stage, HEADER)

    def test_is_read_only_and_bounded(self):
        body = SOURCE.split("static inline void ns_m18_boot3_tail_reach_check", 1)[1]
        body = body.split("// NS_M18_C5_PTCH", 1)[0]
        self.assertNotIn("vm_write_memory", body)
        self.assertIn("candidate_offsets[] = {0u, 4u, 6u, 12u}", body)
        self.assertIn("(logical & 0xfffu)", body)
        self.assertIn("(uint64_t)RAMBase + RAMSize", body)

    def test_uncached_hook_is_preexecute_and_reads_require_live_dr(self):
        self.assertIn("if (!ns_dr_r24_live(bpc)) return;", SOURCE)
        seam = SOURCE.split("store_tracedb_observe(regs_ptr(), (uint32)pc(), opcode);", 1)[1]
        self.assertLess(
            seam.index("ns_m18_boot3_tail_reach_check(regs_ptr(), (uint32)pc());"),
            seam.index("ii->execute(this, opcode);"),
        )


if __name__ == "__main__":
    unittest.main()
