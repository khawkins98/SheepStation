#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Provenance:
#   Upstream repository: ibraud/SheepRazor (GPL-2.0-or-later, author Isaac Braud)
#   Upstream commits / files:
#     - 310e219e91 ("AltiVec floating point: follow the AltiVec manual on every engine")
#       tests/isa/altivec_fp.py
#     - e0509299ed ("tests/isa: check fres and frsqrte against the 32-bit PowerPC manual")
#       tests/isa/fp_estimate.py
#   Local adaptation:
#     Standalone offline unit tests and negative-control ("red") fixtures for
#     SheepShaver/tools/isa_fp_oracle.py, verifying pure-Fraction AltiVec FP
#     manual rules (18 FP ops + vcfsx/vcfux) and scalar fres/frsqrte PEM rules
#     under SheepStation's PPC_ENABLE_FPU_EXCEPTIONS=0 build contract.

"""Offline unit and negative-control tests for SheepShaver/tools/isa_fp_oracle.py."""

from fractions import Fraction
import importlib.util
import sys
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
JIT_TEST_DIR = TOOLS_DIR.parent / "jit-test"
for _sub in (TOOLS_DIR, TOOLS_DIR / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import isa_fp_oracle as oracle  # noqa: E402


def _load_live_runner():
    path = JIT_TEST_DIR / "run-isa-fp-oracles.py"
    spec = importlib.util.spec_from_file_location("run_isa_fp_oracles", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _enc_vx(vd, va, vb, xo, rc=0):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (rc << 10) | xo


def _enc_va(vd, va, vb, vc, xo):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo


def _enc_fres(frd, frb, rc=0):
    return (59 << 26) | (frd << 21) | (frb << 11) | (24 << 1) | rc


def _enc_frsqrte(frd, frb, rc=0):
    return (63 << 26) | (frd << 21) | (frb << 11) | (26 << 1) | rc


class TestAltiVecFpOraclePositive(unittest.TestCase):
    def test_vaddfp_vsubfp_rne_and_nj(self):
        one = 0x3F800000
        one_p1 = 0x3F800001
        half_ulp = 0x33800000
        pos_den = 0x00000001
        neg_den = 0x80000001

        # Ties to even: 1.0 + 0.5ulp -> 1.0; (1.0 + 1ulp) + 0.5ulp -> 1.0 + 2ulp.
        op_add = _enc_vx(8, 1, 2, 10)
        bad, amb = oracle.check_altivec_fp_case(
            "vaddfp", op_add,
            (one, one_p1, pos_den, 0x00000000),
            (half_ulp, half_ulp, neg_den, 0x80000000),
            (0, 0, 0, 0),
            vscr_in=0, cr_in=0xA5C39E71,
            vd_out=(one, 0x3F800002, 0x00000000, 0x00000000),
            cr_out=0xA5C39E71,
        )
        self.assertEqual(bad, [])
        self.assertFalse(amb)

        # With NJ=1, denormal inputs flush to zero of same sign; -den - +den -> -0.
        op_sub = _enc_vx(8, 1, 2, 74)
        bad, amb = oracle.check_altivec_fp_case(
            "vsubfp", op_sub,
            (neg_den, one_p1, 0x7F800000, 0x7F800000),
            (pos_den, half_ulp, 0x7F800000, 0xFF800000),
            (0, 0, 0, 0),
            vscr_in=0x00010000, cr_in=0x12345678,
            vd_out=(0x80000000, 0x3F800000, 0x7FC00000, 0x7F800000),
            cr_out=0x12345678,
        )
        self.assertEqual(bad, [])
        self.assertFalse(amb)

    def test_nj_pre_vs_post_rounding_ambiguity(self):
        # 2^-127 + 2^-127 = 2^-126 (exact normal), but let's craft a tiny result
        # < 2^-126 that rounds up to 0x00800000 (smallest normal) in RNE:
        # 0x007FFFFF = (2^23 - 1) * 2^-149 = 2^-126 - 2^-149.
        # Half of 0x007FFFFF + half of 0x00800000? Use FMA:
        # (1.0 - 2^-24) * 2^-126 = 2^-126 - 2^-150, which is strictly < 2^-126
        # and rounds UP in RNE to 2^-126 (0x00800000).
        a = 0x3F7FFFFF  # 1 - 2^-24
        c = 0x00800000  # 2^-126
        b = 0x80000000  # -0.0
        op_madd = _enc_va(8, 1, 2, 3, 46)

        # NJ=1 allows both +0.0 (pre-rounding flush) and 0x00800000 (post-rounding flush, flagged ambiguous).
        bad0, amb0 = oracle.check_altivec_fp_case(
            "vmaddfp", op_madd, (a, a, a, a), (b, b, b, b), (c, c, c, c),
            vscr_in=0x00010000, cr_in=0, vd_out=(0x00000000,) * 4, cr_out=0,
        )
        self.assertEqual(bad0, [])
        self.assertFalse(amb0)

        bad1, amb1 = oracle.check_altivec_fp_case(
            "vmaddfp", op_madd, (a, a, a, a), (b, b, b, b), (c, c, c, c),
            vscr_in=0x00010000, cr_in=0, vd_out=(0x00800000,) * 4, cr_out=0,
        )
        self.assertEqual(bad1, [])
        self.assertTrue(amb1)

    def test_vmaddfp_vnmsubfp_nan_and_neg_zero(self):
        snan_a = 0x7F801111
        qnan_b = 0xFFC02222
        snan_c = 0xFF803333
        op_nmsub = _enc_va(8, 1, 2, 3, 47)
        # Lane 0: 1*1 - 1 = +0, negated -> -0 (0x80000000)
        # Lane 1: vA is SNaN -> quieted unnegated (0x7FC01111)
        # Lane 2: vA=1, vB=QNaN(-), vC=SNaN(-) -> vB wins, unnegated (0xFFC02222)
        # Lane 3: +0 * +Inf - 1 -> invalid -> default +QNaN (0x7FC00000), unnegated
        bad, _ = oracle.check_altivec_fp_case(
            "vnmsubfp", op_nmsub,
            (0x3F800000, snan_a, 0x3F800000, 0x00000000),
            (0x3F800000, 0x3F800000, qnan_b, 0x3F800000),
            (0x3F800000, 0x3F800000, snan_c, 0x7F800000),
            vscr_in=0, cr_in=0,
            vd_out=(0x80000000, 0x7FC01111, qnan_b, 0x7FC00000),
            cr_out=0,
        )
        self.assertEqual(bad, [])

    def test_vmaxfp_vminfp_and_compares_and_cr6(self):
        # Signed zero tie rules: vmax(+0, -0) = +0, vmin(+0, -0) = -0.
        bad, _ = oracle.check_altivec_fp_case(
            "vmaxfp", _enc_vx(8, 1, 2, 1034),
            (0x00000000, 0x80000000, 0x7FC01234, 0x3F800000),
            (0x80000000, 0x00000000, 0xFF805678, 0x7F805678),
            (0, 0, 0, 0), vscr_in=0, cr_in=0,
            vd_out=(0x00000000, 0x00000000, 0x7FC01234, 0x7FC05678), cr_out=0,
        )
        self.assertEqual(bad, [])

        bad, _ = oracle.check_altivec_fp_case(
            "vminfp", _enc_vx(8, 1, 2, 1098),
            (0x00000000, 0x80000000, 0x00000001, 0x80000001),
            (0x80000000, 0x00000000, 0x80000000, 0x00000000),
            (0, 0, 0, 0), vscr_in=0x00010000, cr_in=0,
            # NJ=1: +den flushes to +0, so min(+0, -0) = -0; -den flushes to -0, min(-0, +0) = -0.
            vd_out=(0x80000000, 0x80000000, 0x80000000, 0x80000000), cr_out=0,
        )
        self.assertEqual(bad, [])

        # vcmpeqfp. all-true -> CR6 = 0x8; non-CR6 bits preserved.
        bad, _ = oracle.check_altivec_fp_case(
            "vcmpeqfp", _enc_vx(8, 1, 2, 198, rc=1),
            (0x00000000, 0x00000001, 0x80000001, 0x3F800000),
            (0x80000000, 0x80000000, 0x00000000, 0x3F800000),
            (0, 0, 0, 0), vscr_in=0x00010000, cr_in=0xA5C39E51,
            vd_out=(0xFFFFFFFF,) * 4, cr_out=0xA5C39E81,
        )
        self.assertEqual(bad, [])

        # vcmpbfp. all in-bounds -> 0 -> CR6 = 0x2.
        bad, _ = oracle.check_altivec_fp_case(
            "vcmpbfp", _enc_vx(8, 1, 2, 966, rc=1),
            (0x3F800000, 0xBF800000, 0x00000000, 0x80000000),
            (0x40000000, 0x40000000, 0x00000001, 0x00000001),
            (0, 0, 0, 0), vscr_in=0, cr_in=0xA5C39E01,
            vd_out=(0, 0, 0, 0), cr_out=0xA5C39E21,
        )
        self.assertEqual(bad, [])

    def test_vrfi_and_fixed_to_fp_and_altivec_estimates(self):
        # vrfin, vrfiz, vrfip, vrfim on 2.5, -2.5, 3.5, -3.5
        rnd = (0x40200000, 0xC0200000, 0x40600000, 0xC0600000)
        for name, xo, exp in (
            ("vrfin", 522, (0x40000000, 0xC0000000, 0x40800000, 0xC0800000)),
            ("vrfiz", 586, (0x40000000, 0xC0000000, 0x40400000, 0xC0400000)),
            ("vrfip", 650, (0x40400000, 0xC0000000, 0x40800000, 0xC0400000)),
            ("vrfim", 714, (0x40000000, 0xC0400000, 0x40400000, 0xC0800000)),
        ):
            bad, _ = oracle.check_altivec_fp_case(
                name, _enc_vx(8, 0, 2, xo), (0, 0, 0, 0), rnd, (0, 0, 0, 0),
                vscr_in=0, cr_in=0, vd_out=exp, cr_out=0,
            )
            self.assertEqual(bad, [], name)

        # vcfsx / vcfux with uimm=0 and uimm=4
        bad, _ = oracle.check_altivec_fp_case(
            "vcfsx", _enc_vx(8, 0, 2, 842), (0, 0, 0, 0),
            (0x01000001, 0x01000003, 0xFEFFFFFF, 0xFEFFFFFD), (0, 0, 0, 0),
            vscr_in=0, cr_in=0,
            vd_out=(0x4B800000, 0x4B800002, 0xCB800000, 0xCB800002), cr_out=0,
        )
        self.assertEqual(bad, [])

        bad, _ = oracle.check_altivec_fp_case(
            "vcfux", _enc_vx(8, 4, 2, 778), (0, 0, 0, 0),
            (0x00000010, 0x00000020, 0x80000000, 0xFFFFFFFF), (0, 0, 0, 0),
            vscr_in=0, cr_in=0,
            vd_out=(0x3F800000, 0x40000000, 0x4D000000, 0x4D800000), cr_out=0,
        )
        self.assertEqual(bad, [])

        # AltiVec estimates (specials + valid in-bound finite lanes)
        for name, xo, vb, out in (
            ("vrefp", 266, (0x00000000, 0x80000000, 0x40400000, 0x7FC01234),
             (0x7F800000, 0xFF800000, 0x3EAAAAAB, 0x7FC01234)),
            ("vrsqrtefp", 330, (0x00000000, 0xBF800000, 0x40800000, 0xFF801234),
             (0x7F800000, 0x7FC00000, 0x3F000000, 0xFFC01234)),
            ("vexptefp", 394, (0x00000000, 0xFF800000, 0x3F800000, 0x7F801234),
             (0x3F800000, 0x00000000, 0x40000000, 0x7FC01234)),
            ("vlogefp", 458, (0x00000000, 0xBF800000, 0x40800000, 0x7F801234),
             (0xFF800000, 0x7FC00000, 0x40000000, 0x7FC01234)),
        ):
            bad, _ = oracle.check_altivec_fp_case(
                name, _enc_vx(8, 0, 2, xo), (0, 0, 0, 0), vb, (0, 0, 0, 0),
                vscr_in=0, cr_in=0, vd_out=out, cr_out=0,
            )
            self.assertEqual(bad, [], name)

    def test_scalar_fres_frsqrte_positive(self):
        # fres(3.0) ~= 1/3 as binary32 (low 29 bits clear), FPRF = +norm (0x4).
        frb = 0x4008000000000000  # 3.0
        frd = 0x3FD5555560000000  # float(1/3) = 0x3eaaaaab
        bad = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=1),
            frb_in=frb, fpscr_in=0x00000000, cr_in=0xA5C39E71,
            frd_out=frd, fpscr_out=0x00004000, cr_out=0xA0C39E71,
            check_exceptions=False,
        )
        self.assertEqual(bad, [])

        # frsqrte(4.0) = 0.5, FPRF = +norm (0x4).
        bad = oracle.check_scalar_estimate_case(
            "frsqrte", _enc_frsqrte(1, 2, rc=0),
            frb_in=0x4010000000000000, fpscr_in=0x00000003, cr_in=0xA5C39E71,
            frd_out=0x3FE0000000000000, fpscr_out=0x00004003, cr_out=0xA5C39E71,
            check_exceptions=False,
        )
        self.assertEqual(bad, [])

        # fres overflow under RN=1 (RTZ) produces +FLT_MAX (0x47EFFFFFE0000000), FPRF=+norm (0x4).
        bad = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=0),
            frb_in=0x3730000000000000, fpscr_in=0x00000001, cr_in=0,
            frd_out=0x47EFFFFFE0000000, fpscr_out=0x00004001, cr_out=0,
            check_exceptions=False,
        )
        self.assertEqual(bad, [])


class TestAltiVecAndScalarOracleNegativeControls(unittest.TestCase):
    """Red/negative tests proving the oracle catches every documented bug class."""

    def test_rejects_vaddfp_wrong_rounding_under_non_rne(self):
        # 1.0 + 0.5ulp rounded toward +Inf gives 1.0 + 1ulp (0x3F800001), which violates
        # ALTIVECPEM RNE independence from FPSCR[RN] (the L1 bug class).
        bad, _ = oracle.check_altivec_fp_case(
            "vaddfp", _enc_vx(8, 1, 2, 10),
            (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
            (0x33800000, 0x33800000, 0x33800000, 0x33800000),
            (0, 0, 0, 0), vscr_in=0, cr_in=0,
            vd_out=(0x3F800001, 0x3F800000, 0x3F800000, 0x3F800000), cr_out=0,
        )
        self.assertTrue(bad)

    def test_rejects_wrong_nan_precedence_and_unquieted_snan(self):
        qnan_a = 0x7FC01111
        snan_b = 0x7F802222
        # Choosing vB's NaN (even quieted) over vA's QNaN must fail.
        bad, _ = oracle.check_altivec_fp_case(
            "vaddfp", _enc_vx(8, 1, 2, 10),
            (qnan_a, 0x3F800000, 0x3F800000, 0x3F800000),
            (snan_b, 0x3F800000, 0x3F800000, 0x3F800000),
            (0, 0, 0, 0), vscr_in=0, cr_in=0,
            vd_out=(0x7FC02222, 0x40000000, 0x40000000, 0x40000000), cr_out=0,
        )
        self.assertTrue(bad)

        # Unquieted SNaN on vA/vB/vC must fail across arithmetic and estimates.
        bad_snan, _ = oracle.check_altivec_fp_case(
            "vlogefp", _enc_vx(8, 0, 2, 458),
            (0, 0, 0, 0), (snan_b, 0x3F800000, 0x3F800000, 0x3F800000),
            (0, 0, 0, 0), vscr_in=0, cr_in=0,
            vd_out=(snan_b, 0x00000000, 0x00000000, 0x00000000), cr_out=0,
        )
        self.assertTrue(bad_snan)

        bad_fma_prec, _ = oracle.check_altivec_fp_case(
            "vmaddfp", _enc_va(8, 1, 2, 3, 46),
            (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
            (qnan_a, 0x3F800000, 0x3F800000, 0x3F800000),
            (snan_b, 0x3F800000, 0x3F800000, 0x3F800000),
            vscr_in=0, cr_in=0,
            vd_out=(0x7FC02222, 0x40000000, 0x40000000, 0x40000000), cr_out=0,
        )
        self.assertTrue(bad_fma_prec)

    def test_rejects_vnmsubfp_negated_nan_and_plus_zero(self):
        qnan_a = 0x7FC01234
        # Negated NaN (0xFFC01234) must be rejected.
        bad_neg_nan, _ = oracle.check_altivec_fp_case(
            "vnmsubfp", _enc_va(8, 1, 2, 3, 47),
            (qnan_a, 0x3F800000, 0x3F800000, 0x3F800000),
            (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
            (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
            vscr_in=0, cr_in=0,
            vd_out=(0xFFC01234, 0x80000000, 0x80000000, 0x80000000), cr_out=0,
        )
        self.assertTrue(bad_neg_nan)

        # +0 instead of -0 when vA*vC == vB must be rejected.
        bad_plus_zero, _ = oracle.check_altivec_fp_case(
            "vnmsubfp", _enc_va(8, 1, 2, 3, 47),
            (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
            (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
            (0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000),
            vscr_in=0, cr_in=0,
            vd_out=(0x00000000, 0x80000000, 0x80000000, 0x80000000), cr_out=0,
        )
        self.assertTrue(bad_plus_zero)

    def test_rejects_fres_out_of_bound_and_low29_nonzero(self):
        frb = 0x4008000000000000  # 3.0 -> 1/3
        # Non-zero low 29 fraction bits (double precision rather than single) must fail.
        bad_low29 = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=0),
            frb_in=frb, fpscr_in=0, cr_in=0,
            frd_out=0x3FD5555555555555, fpscr_out=0x00004000, cr_out=0,
            check_exceptions=False,
        )
        self.assertTrue(bad_low29)

        # Outside 1/256 bound: 0.3359375 (1/3 + 1/384 ~ 0.3359375 -> |est-1/3|/(1/3) ~ 1/128 > 1/256).
        # 0x3FD5800000000000 is 0.3359375 (single-representable, low 29 bits clear, outside 1/256).
        bad_bound = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=0),
            frb_in=frb, fpscr_in=0, cr_in=0,
            frd_out=0x3FD5800000000000, fpscr_out=0x00004000, cr_out=0,
            check_exceptions=False,
        )
        self.assertTrue(bad_bound)

        # +Inf must be rejected on ordinary finite inputs (such as 3.0) under RNE.
        bad_inf = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=0),
            frb_in=frb, fpscr_in=0, cr_in=0,
            frd_out=0x7FF0000000000000, fpscr_out=0x00005000, cr_out=0,
            check_exceptions=False,
        )
        self.assertTrue(bad_inf)

    def test_rejects_frsqrte_out_of_bound(self):
        # frsqrte(4.0): true value 0.5, allowed interval [0.5 * 31/32, 0.5 * 33/32].
        # 0.52 = 0.5 * 1.04 > 0.5 * 33/32 (0.515625) -> 0x3FE0A3D70A3D70A4 must fail.
        bad_hi = oracle.check_scalar_estimate_case(
            "frsqrte", _enc_frsqrte(1, 2, rc=0),
            frb_in=0x4010000000000000, fpscr_in=0, cr_in=0,
            frd_out=0x3FE0A3D70A3D70A4, fpscr_out=0x00004000, cr_out=0,
            check_exceptions=False,
        )
        self.assertTrue(bad_hi)

        # 0.48 < 0.5 * 31/32 (0.484375) -> 0x3FDEB851EB851EB8 must fail.
        bad_lo = oracle.check_scalar_estimate_case(
            "frsqrte", _enc_frsqrte(1, 2, rc=0),
            frb_in=0x4010000000000000, fpscr_in=0, cr_in=0,
            frd_out=0x3FDEB851EB851EB8, fpscr_out=0x00004000, cr_out=0,
            check_exceptions=False,
        )
        self.assertTrue(bad_lo)

    def test_rejects_cr6_and_fprf_and_cr1_mismatches(self):
        # Record compare must update CR6 and leave all other CR nibbles intact.
        bad_cr6, _ = oracle.check_altivec_fp_case(
            "vcmpeqfp", _enc_vx(8, 1, 2, 198, rc=1),
            (0x3F800000,) * 4, (0x3F800000,) * 4, (0, 0, 0, 0),
            vscr_in=0, cr_in=0xA5C39E51,
            vd_out=(0xFFFFFFFF,) * 4, cr_out=0xA5C39E51,
        )
        self.assertTrue(bad_cr6)

        bad_cr_clobber, _ = oracle.check_altivec_fp_case(
            "vcmpeqfp", _enc_vx(8, 1, 2, 198, rc=0),
            (0x3F800000,) * 4, (0x3F800000,) * 4, (0, 0, 0, 0),
            vscr_in=0, cr_in=0xA5C39E51,
            vd_out=(0xFFFFFFFF,) * 4, cr_out=0xA5C39E81,
        )
        self.assertTrue(bad_cr_clobber)

        # Scalar fres. wrong FPRF class and wrong CR1 must fail.
        bad_fprf = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=1),
            frb_in=0x4008000000000000, fpscr_in=0, cr_in=0xA5C39E71,
            frd_out=0x3FD5555560000000, fpscr_out=0x00008000, cr_out=0xA0C39E71,
            check_exceptions=False,
        )
        self.assertTrue(bad_fprf)

        bad_cr1 = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=1),
            frb_in=0x4008000000000000, fpscr_in=0, cr_in=0xA5C39E71,
            frd_out=0x3FD5555560000000, fpscr_out=0x00004000, cr_out=0xA5C39E71,
            check_exceptions=False,
        )
        self.assertTrue(bad_cr1)


class TestScalarExceptionsModeAndLiveRunnerOffline(unittest.TestCase):
    def test_scalar_exceptions_enabled_mode_checks_sticky_and_suppression(self):
        # With check_exceptions=True and VE=1 on SNaN, frD/FPRF stay unchanged and
        # FX/FEX/VX/VXSNAN are required, reflected in CR1 when Rc=1.
        frd_keep = 0x4000000000000000
        fpscr_in = oracle.FPSCR_VE
        fpscr_out = (
            fpscr_in | oracle.FPSCR_FX | oracle.FPSCR_FEX
            | oracle.FPSCR_VX | oracle.FPSCR_VXSNAN
        )
        bad = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=1),
            frb_in=0x7FF02468A0000001, fpscr_in=fpscr_in, cr_in=0xA5C39E71,
            frd_out=frd_keep, fpscr_out=fpscr_out, cr_out=0xAEC39E71,
            frd_in=frd_keep, check_exceptions=True,
        )
        self.assertEqual(bad, [])

        # Missing VXSNAN must be rejected when check_exceptions=True.
        bad_missing = oracle.check_scalar_estimate_case(
            "fres", _enc_fres(1, 2, rc=1),
            frb_in=0x7FF02468A0000001, fpscr_in=fpscr_in, cr_in=0xA5C39E71,
            frd_out=frd_keep, fpscr_out=fpscr_in, cr_out=0xA0C39E71,
            frd_in=frd_keep, check_exceptions=True,
        )
        self.assertTrue(bad_missing)

    def test_live_runner_covers_all_18_altivec_ops_plus_casts_and_scalar_estimates(self):
        mod = _load_live_runner()
        av_cases = mod.build_altivec_cases()
        sc_cases = mod.build_scalar_estimate_cases()
        seen_av = {c["op_name"] for c in av_cases}
        seen_sc = {c["op_name"] for c in sc_cases}
        self.assertEqual(seen_av, oracle.ALTIVEC_FP_OPS | oracle.ALTIVEC_FIXED_TO_FP_OPS)
        self.assertEqual(seen_sc, {"fres", "frsqrte"})
        # Both NJ=0/1 and RN=0..3 are covered across AltiVec ops.
        self.assertEqual({(c["vscr_in"] >> 16) & 1 for c in av_cases}, {0, 1})
        self.assertEqual({c["rn"] for c in av_cases}, {0, 1, 2, 3})
        self.assertEqual({c["fpscr_in"] & 3 for c in sc_cases}, {0, 1, 2, 3})

    def test_live_runner_batch_parser_and_corrupt_control(self):
        mod = _load_live_runner()
        av_cases = mod.build_altivec_cases()[:1]
        case = av_cases[0]
        # vaddfp: 1.0 + 0.5ulp -> 1.0, (1+1ulp)+0.5ulp -> 1+2ulp, -1.0 + -0.5ulp -> -1.0, (-1-1ulp)+-0.5ulp -> -1-2ulp
        stderr = (
            f"=== VECTOR {case['name']} ===\n"
            f"NS_TEST_JIT: native blocks executed=2 reached_sentinel=1\n"
            f"REGDUMP: CR={case['cr_in']:08x} FPR31=fff80000{case['rn']:08x} "
            f"VR{case['vd']}=3f8000003f800002bf800000bf800002\n"
        )
        parsed = mod.parse_batch_regdumps(stderr)
        failures, _ = mod.score_results(av_cases, parsed, "jit", corrupt_oracle=False)
        self.assertEqual(failures, [])
        corrupt_failures, _ = mod.score_results(av_cases, parsed, "jit", corrupt_oracle=True)
        self.assertEqual(len(corrupt_failures), 1)


if __name__ == "__main__":
    unittest.main()
