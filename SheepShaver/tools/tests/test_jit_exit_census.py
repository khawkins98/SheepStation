#!/usr/bin/env python3
"""Offline unit tests for #15 ns_jit_exit_census.h classification, packing, and formatting."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

CPP_HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ns_jit_exit_census.h"

int main(void) {
    NsJitExitCensusState st;
    ns_jit_exit_census_reset(&st);

    /* Pack FPSCR(RN=2, NI=1), VSCR(NJ=1), MSR(FP=1,VEC=0,DR=1,IR=1,PR=1), denorm, Rc=1, arena=1 */
    const uint32_t fpscr = 0x6u; /* RN=2 | NI=1(bit2) */
    const uint32_t vscr = 0x00010000u; /* NJ */
    const uint32_t msr = (1u << 13) | (1u << 4) | (1u << 5) | (1u << 14);
    const uint32_t sig = ns_jit_exit_pack_why(fpscr, vscr, msr, JIT_FP_IN_DENORM, true, true);
    assert((sig & 3u) == 2u);
    assert(((sig >> 2) & 1u) == 1u);
    assert(((sig >> 3) & 1u) == 1u);
    assert(((sig >> 4) & 1u) == 1u);
    assert(((sig >> 5) & 1u) == 0u);
    assert(((sig >> 6) & 1u) == 1u);
    assert(((sig >> 7) & 1u) == 1u);
    assert(((sig >> 8) & 1u) == 1u);
    assert(((sig >> 9) & 7u) == JIT_FP_IN_DENORM);
    assert(((sig >> 12) & 1u) == 1u);
    assert(((sig >> 13) & 1u) == 1u);

    /* Candidate encodings:
     * - fres (op 59, xo5 24, Rc=0 and Rc=1)
     * - frsqrte (op 63, xo5 26, Rc=1)
     * - vrfip (op 4, vx_xo 650)
     * - vrfim (op 4, vx_xo 714)
     * - vcmpbfp (op 4, vx_xo 966 and 1990)
     */
    const uint32_t op_fres = (59u << 26) | (24u << 1);
    const uint32_t op_fres_dot = op_fres | 1u;
    const uint32_t op_frsqrte_dot = (63u << 26) | (26u << 1) | 1u;
    const uint32_t op_vrfip = (4u << 26) | 650u;
    const uint32_t op_vrfim = (4u << 26) | 714u;
    const uint32_t op_vcmpbfp = (4u << 26) | 966u;
    const uint32_t op_vcmpbfp_rc = (4u << 26) | 1990u;

    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_FP_NI_COLD, "fres", op_fres, 0x1000u, sig);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_UNHANDLED, "fres.", op_fres_dot, 0x1004u, sig);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_UNHANDLED, "frsqrte.", op_frsqrte_dot, 0x1008u, sig);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_VFP_NJ1_COLD, "vrfip", op_vrfip, 0x100cu, sig);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_UNHANDLED, "vrfim", op_vrfim, 0x1010u, sig);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_UNHANDLED, "vcmpbfp", op_vcmpbfp, 0x1014u, sig);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_UNHANDLED, "vcmpbfp.", op_vcmpbfp_rc, 0x1018u, sig);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_XLATE_SLOW, "lwz", 0x80640000u, 0x101cu, 0u);
    ns_jit_exit_census_record_exit(&st, JIT_EXIT_WHY_XLATE_SLOW, "lwz", 0x80640000u, 0x1020u, 0u);

    assert(st.total_interp_exits == 9);
    assert(st.by_cause[JIT_EXIT_WHY_FP_NI_COLD] == 1);
    assert(st.by_cause[JIT_EXIT_WHY_VFP_NJ1_COLD] == 1);
    assert(st.by_cause[JIT_EXIT_WHY_XLATE_SLOW] == 2);
    assert(st.by_cause[JIT_EXIT_WHY_UNHANDLED] == 5);
    assert(st.cand_fres == 2);
    assert(st.cand_frsqrte == 1);
    assert(st.cand_fp_rc1 == 2);
    assert(st.cand_vrfip == 1);
    assert(st.cand_vrfim == 1);
    assert(st.cand_vcmpbfp == 2);
    assert(st.cand_vcmpbfp_rc == 1);

    ns_jit_exit_census_record_fp_slow(&st, 1, JIT_FPSLOW_TINY_DENORM_SINGLE);
    ns_jit_exit_census_record_fp_slow(&st, 5, JIT_FPSLOW_NON_BINARY32_FMA);
    assert(st.total_fp_slow == 2);
    assert(st.cand_tiny_denorm_single == 1);

    ns_jit_exit_census_record_block_fallback(&st, JIT_BLK_FB_DR_ARENA);
    ns_jit_exit_census_record_block_fallback(&st, JIT_BLK_FB_VM_SHADOW);
    assert(st.total_block_fallbacks == 2);

    ns_jit_exit_census_format(stdout, &st, 10);

    NsJitXlateSlowCauses xc;
    ns_jit_exit_census_xlate_slow_reset(&xc);
    xc.straddle_ram_scalar = 11;
    xc.straddle_ram_wide = 22;
    xc.straddle_redirect = 3;
    xc.straddle_fault = 4;
    xc.fault_dsi = 55;
    xc.unserved = 6;
    xc.ea_wrap = 7;
    ns_jit_exit_census_xlate_slow_format(stdout, &xc);

    printf("EXIT_CENSUS_TEST_OK\n");
    return 0;
}
"""


class JitExitCensusTests(unittest.TestCase):
    def test_classification_and_formatting(self):
        with tempfile.TemporaryDirectory(prefix="jit-exit-census-") as td:
            src = Path(td) / "test_exit_census.cpp"
            exe = Path(td) / "test_exit_census"
            src.write_text(CPP_HARNESS, encoding="utf-8")
            subprocess.run([
                "c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "src/include"),
                str(src), "-o", str(exe),
            ], check=True, timeout=60)
            res = subprocess.run([str(exe)], check=True, text=True, capture_output=True, timeout=30)
            self.assertIn("EXIT_CENSUS_TEST_OK", res.stdout)
            self.assertIn("candidates fres=2 frsqrte=1 fp_rc1=2 vrfip=1 vrfim=1 vcmpbfp=2(rc=1) tiny_denorm_single=1",
                          res.stdout)
            self.assertIn("cause=xlate-slow form=lwz", res.stdout)
            self.assertIn("reason=tiny-denorm-single", res.stdout)
            self.assertIn(
                "[JIT-EXIT-CENSUS] xlate_slow_causes straddle_ram_scalar=11 "
                "straddle_ram_wide=22 straddle_redirect=3 straddle_fault=4 "
                "fault_dsi=55 unserved=6 ea_wrap=7",
                res.stdout,
            )


if __name__ == "__main__":
    unittest.main()
