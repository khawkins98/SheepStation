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
#     Pure-Fraction reference verifiers for all 18 AltiVec FP instructions plus
#     vcfsx/vcfux, and 32-bit PowerPC scalar fres/frsqrte estimates.
#     NOTE on PPC_ENABLE_FPU_EXCEPTIONS=0: sticky FPSCR exception / FEX / OX /
#     UX / ZX / VXSNAN / VXSQRT checks (and VE/ZE frD suppression) from
#     upstream fp_estimate.py are intentionally omitted by default when
#     check_exceptions=False because SheepStation builds with
#     PPC_ENABLE_FPU_EXCEPTIONS=0 (Decision #6 in ppc-config.hpp).

"""Pure-Fraction PowerPC scalar estimate and AltiVec FP ISA verifiers."""

from fractions import Fraction
import math

# ---------------------------------------------------------------------------
# Binary32 / AltiVec constants and helpers (ALTIVECPEM Rev. 3)
# ---------------------------------------------------------------------------

F32_SIGN = 0x80000000
F32_QUIET = 0x00400000
F32_DNAN = 0x7FC00000
F32_TWO_M126 = Fraction(1, 1 << 126)
F32_TWO_M149 = Fraction(1, 1 << 149)
F32_MAX_FINITE = Fraction(((1 << 24) - 1) << 104)

ALTIVEC_FP_OPS = frozenset({
    "vaddfp", "vsubfp", "vmaxfp", "vminfp", "vmaddfp", "vnmsubfp",
    "vrefp", "vrsqrtefp", "vexptefp", "vlogefp",
    "vrfin", "vrfiz", "vrfip", "vrfim",
    "vcmpeqfp", "vcmpgefp", "vcmpgtfp", "vcmpbfp",
})
ALTIVEC_FIXED_TO_FP_OPS = frozenset({"vcfsx", "vcfux"})
ALTIVEC_ESTIMATES = frozenset({"vrefp", "vrsqrtefp", "vexptefp", "vlogefp"})


def f32_isnan(x):
    return (x & 0x7FFFFFFF) > 0x7F800000


def f32_isinf(x):
    return (x & 0x7FFFFFFF) == 0x7F800000


def f32_isden(x):
    return (x & 0x7F800000) == 0 and (x & 0x007FFFFF) != 0


def f32_iszero(x):
    return (x & 0x7FFFFFFF) == 0


def f32_val(x):
    """Exact rational value of a finite IEEE binary32 word."""
    e = (x >> 23) & 0xFF
    m = x & 0x007FFFFF
    v = Fraction(m, 1 << 149) if e == 0 else Fraction(m | 0x00800000) * (Fraction(2) ** (e - 150))
    return -v if (x & F32_SIGN) else v


def f32_flush(x, nj):
    return (x & F32_SIGN) if (nj and f32_isden(x)) else x


def f32_round_rne(a, sign):
    """Round |a| > 0 to IEEE binary32 nearest-even with gradual underflow."""
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if Fraction(2) ** e > a:
        e -= 1
    q = Fraction(2) ** (max(e, -126) - 23)
    n = a / q
    i = n.numerator // n.denominator
    r = n - i
    if r > Fraction(1, 2) or (r == Fraction(1, 2) and (i & 1)):
        i += 1
    res = i * q
    if res >= (1 << 128):
        return sign | 0x7F800000
    if res < F32_TWO_M126:
        return sign | int(res / F32_TWO_M149)
    ee = res.numerator.bit_length() - res.denominator.bit_length()
    if Fraction(2) ** ee > res:
        ee -= 1
    m = res / (Fraction(2) ** (ee - 23))
    return sign | ((ee + 127) << 23) | (int(m) & 0x007FFFFF)


def f32_deliver(v, nj, zsign=0):
    """Deliver exact value v as (word, ambiguous_alt) under VSCR[NJ].

    ALTIVECPEM Rev. 3 s3.2.1.2 vs s3.2.4.6 leaves open whether NJ tests
    underflow before or after rounding when a tiny exact value rounds up to the
    smallest normal number (0x00800000 / 0x80800000); accept both and flag the
    post-rounding normal word via alternative.
    """
    if v == 0:
        return zsign, None
    s = F32_SIGN if v < 0 else 0
    a = -v if v < 0 else v
    w = f32_round_rne(a, s)
    if nj and a < F32_TWO_M126:
        return s, (w if (w & 0x7FFFFFFF) == 0x00800000 else None)
    return w, None


def f32_first_nan(*xs):
    for x in xs:
        if f32_isnan(x):
            return x | F32_QUIET
    return None


def altivec_add(a, b, nj, sub=False):
    n = f32_first_nan(a, b)
    if n is not None:
        return n, None
    a, b = f32_flush(a, nj), f32_flush(b, nj)
    if sub:
        b ^= F32_SIGN
    if f32_isinf(a) or f32_isinf(b):
        if f32_isinf(a) and f32_isinf(b) and ((a ^ b) & F32_SIGN):
            return F32_DNAN, None
        return (a if f32_isinf(a) else b), None
    z = (a & b & F32_SIGN) if (f32_iszero(a) and f32_iszero(b)) else 0
    return f32_deliver(f32_val(a) + f32_val(b), nj, z)


def altivec_fma(a, b, c, nj, neg=False):
    """Compute vA*vC + vB, or for vnmsubfp -(vA*vC - vB) rounded once."""
    n = f32_first_nan(a, b, c)
    if n is not None:
        return n, None
    a, b, c = f32_flush(a, nj), f32_flush(b, nj), f32_flush(c, nj)
    if neg:
        b ^= F32_SIGN
    ps = (a ^ c) & F32_SIGN
    if (f32_isinf(a) and f32_iszero(c)) or (f32_iszero(a) and f32_isinf(c)):
        return F32_DNAN, None
    alt = None
    if f32_isinf(a) or f32_isinf(c):
        if f32_isinf(b) and ((b & F32_SIGN) != ps):
            return F32_DNAN, None
        r = ps | 0x7F800000
    elif f32_isinf(b):
        r = b
    else:
        p = f32_val(a) * f32_val(c)
        z = ps if (p == 0 and f32_iszero(b) and ((b & F32_SIGN) == ps)) else 0
        r, alt = f32_deliver(p + f32_val(b), nj, z)
    if neg:
        r ^= F32_SIGN
        alt = None if alt is None else (alt ^ F32_SIGN)
    return r, alt


def _f32_order(x):
    if f32_isinf(x):
        return (-1 if (x & F32_SIGN) else 1, Fraction(0))
    return (0, f32_val(x))


def altivec_maxmin(a, b, nj, ismax):
    n = f32_first_nan(a, b)
    if n is not None:
        return n, None
    a, b = f32_flush(a, nj), f32_flush(b, nj)
    if f32_iszero(a) and f32_iszero(b):
        return ((a & b) if ismax else (a | b)) & F32_SIGN, None
    if ismax:
        return (a if _f32_order(a) >= _f32_order(b) else b), None
    return (a if _f32_order(a) < _f32_order(b) else b), None


def altivec_compare(name, a, b, nj):
    if name == "vcmpbfp":
        if f32_isnan(a) or f32_isnan(b):
            return 0xC0000000
        a, b = f32_flush(a, nj), f32_flush(b, nj)
        le = _f32_order(a) <= _f32_order(b)
        ge = _f32_order(a) >= _f32_order(b ^ F32_SIGN)
        return (0 if le else 0x80000000) | (0 if ge else 0x40000000)
    if f32_isnan(a) or f32_isnan(b):
        return 0
    oa, ob = _f32_order(f32_flush(a, nj)), _f32_order(f32_flush(b, nj))
    matched = {"vcmpeqfp": oa == ob, "vcmpgefp": oa >= ob, "vcmpgtfp": oa > ob}[name]
    return 0xFFFFFFFF if matched else 0


def altivec_round_int(name, b, nj):
    if f32_isnan(b):
        return b | F32_QUIET
    b = f32_flush(b, nj)
    if f32_isinf(b) or f32_iszero(b):
        return b
    v = f32_val(b)
    fl = v.numerator // v.denominator
    if name == "vrfim":
        i = fl
    elif name == "vrfip":
        i = fl if fl == v else fl + 1
    elif name == "vrfiz":
        i = fl if (v >= 0 or fl == v) else fl + 1
    else:  # vrfin: ties to even
        r = v - fl
        i = fl + 1 if (r > Fraction(1, 2) or (r == Fraction(1, 2) and (fl & 1))) else fl
    if i == 0:
        return b & F32_SIGN
    return f32_deliver(Fraction(i), nj)[0]


def altivec_cvt_fixed_to_fp(name, b_word, uimm, nj):
    """Exact RNE binary32 conversion for vcfsx / vcfux."""
    if name == "vcfsx":
        iv = b_word - 0x100000000 if (b_word & 0x80000000) else b_word
    elif name == "vcfux":
        iv = b_word
    else:
        raise ValueError(f"unexpected fixed-to-fp op {name!r}")
    return f32_deliver(Fraction(iv, 1 << uimm), nj, zsign=0)[0]


def altivec_estimate_error(name, b, got, nj):
    """Return None if `got` meets the ALTIVECPEM estimate rules for `b`, else reason."""
    if f32_isnan(b):
        want = b | F32_QUIET
        return None if got == want else f"want quieted NaN {want:08x}, got {got:08x}"
    b = f32_flush(b, nj)
    if nj and f32_isden(got):
        return f"denormal result {got:08x} under VSCR[NJ]=1"
    special = {
        "vrefp": {0x00000000: 0x7F800000, 0x80000000: 0xFF800000,
                  0x7F800000: 0x00000000, 0xFF800000: 0x80000000},
        "vrsqrtefp": {0x00000000: 0x7F800000, 0x80000000: 0xFF800000,
                      0x7F800000: 0x00000000, 0xFF800000: F32_DNAN},
        "vlogefp": {0x00000000: 0xFF800000, 0x80000000: 0xFF800000,
                    0x7F800000: 0x7F800000, 0xFF800000: F32_DNAN},
        "vexptefp": {0x00000000: 0x3F800000, 0x80000000: 0x3F800000,
                     0x7F800000: 0x7F800000, 0xFF800000: 0x00000000},
    }[name]
    if b in special:
        want = special[b]
        return None if got == want else f"want {want:08x}, got {got:08x}"
    x = f32_val(b)
    if name in ("vrsqrtefp", "vlogefp") and x < 0:
        return None if got == F32_DNAN else f"want default NaN {F32_DNAN:08x}, got {got:08x}"
    if f32_isnan(got):
        return f"unexpected NaN {got:08x} for finite operand {b:08x}"

    if name == "vrefp":
        r = Fraction(1) / x
        ar = abs(r)
        tol = ar / 4096
        if ar > F32_MAX_FINITE:
            want_sign = F32_SIGN if r < 0 else 0
            return None if (f32_isinf(got) and (got & F32_SIGN) == want_sign) else f"want inf, got {got:08x}"
        if f32_isinf(got):
            return None if (ar + tol > F32_MAX_FINITE and (got & F32_SIGN) == (F32_SIGN if r < 0 else 0)) else f"unexpected inf {got:08x}"
        gv = f32_val(got)
        if ar < F32_TWO_M126:
            if nj:
                if f32_iszero(got):
                    return None
                if ar + tol >= F32_TWO_M126 and abs(gv - r) <= tol:
                    return None
                return f"want zero or threshold-crossing estimate under NJ, got {got:08x}"
            tol = max(tol, F32_TWO_M149)
        if abs(gv - r) <= tol:
            return None
        return f"vrefp error {float(abs(gv - r)):.3g} exceeds {float(tol):.3g}"

    if name == "vrsqrtefp":
        if (got & F32_SIGN) or f32_isinf(got) or f32_iszero(got):
            return f"vrsqrtefp invalid estimate {got:08x}"
        gv = f32_val(got)
        lo = Fraction(4095, 4096) ** 2
        hi = Fraction(4097, 4096) ** 2
        prod = gv * gv * x
        if lo <= prod <= hi:
            return None
        return f"vrsqrtefp bound failed: got={got:08x} est^2*x={float(prod):.8f}"

    xf = float(x)
    if name == "vlogefp":
        t = math.log2(xf)
        tol = 2.0 ** -5
        if abs(xf - 1.0) > 0.125 and t != 0.0:
            tol = min(tol, abs(t) / 8.0)
    else:  # vexptefp
        if x.denominator == 1:
            ei = x.numerator
            if ei >= 128:
                return None if got == 0x7F800000 else f"want +inf, got {got:08x}"
            if ei >= -149:
                if nj and ei < -126:
                    return None if got == 0x00000000 else f"want +0 under NJ, got {got:08x}"
                want = f32_deliver(Fraction(2) ** ei, nj)[0]
                return None if got == want else f"exact integer exp2 want {want:08x}, got {got:08x}"
        t = math.inf if xf > 200.0 else (0.0 if xf < -200.0 else 2.0 ** xf)
        tol = t / 16.0

    big = float(F32_MAX_FINITE)
    if math.isinf(t) or abs(t) > big:
        want_sign = F32_SIGN if t < 0 else 0
        return None if (f32_isinf(got) and (got & F32_SIGN) == want_sign) else f"want inf, got {got:08x}"
    if f32_isinf(got):
        return None if (abs(t) + tol > big and (got & F32_SIGN) == (F32_SIGN if t < 0 else 0)) else f"unexpected inf {got:08x} for {t:g}"
    gv = float(f32_val(got))
    lo_f = 2.0 ** -126
    if abs(t) < lo_f:
        if nj:
            return None if (f32_iszero(got) or abs(t) + tol >= lo_f) else f"want zero under NJ, got {got:08x}"
        tol = max(tol, 2.0 ** -149)
    if abs(gv - t) <= tol * (1.0 + 1e-12):
        return None
    return f"{name} error {abs(gv - t):.3g} exceeds {tol:.3g} (exact {t:.6g})"


def altivec_expect(name, op_word, va, vb, vc, nj):
    """Return 4-lane expectations: (word, alt) or None for estimates."""
    out = []
    uimm = (op_word >> 16) & 31
    for w in range(4):
        a, b, c = va[w], vb[w], vc[w]
        if name in ("vaddfp", "vsubfp"):
            out.append(altivec_add(a, b, nj, sub=(name == "vsubfp")))
        elif name in ("vmaxfp", "vminfp"):
            out.append(altivec_maxmin(a, b, nj, ismax=(name == "vmaxfp")))
        elif name in ("vmaddfp", "vnmsubfp"):
            out.append(altivec_fma(a, b, c, nj, neg=(name == "vnmsubfp")))
        elif name.startswith("vcmp"):
            out.append((altivec_compare(name, a, b, nj), None))
        elif name.startswith("vrfi"):
            out.append((altivec_round_int(name, b, nj), None))
        elif name in ALTIVEC_FIXED_TO_FP_OPS:
            out.append((altivec_cvt_fixed_to_fp(name, b, uimm, nj), None))
        else:
            out.append(None)
    return out


def check_altivec_fp_case(name, op_word, va, vb, vc, vscr_in, cr_in, vd_out, cr_out):
    """Validate 4 output lanes and CR/CR6 against ALTIVECPEM Rev. 3.

    Returns (errors, ambiguous) where `ambiguous` is True if any lane used the
    documented NJ pre-vs-post-rounding smallest-normal alternative.
    """
    base = name.replace("[.]", "").rstrip(".")
    record = base.startswith("vcmp") and bool((op_word >> 10) & 1)
    nj = (vscr_in >> 16) & 1
    want = altivec_expect(base, op_word, va, vb, vc, nj)
    bad = []
    ambiguous = False
    for w in range(4):
        if want[w] is None:
            why = altivec_estimate_error(base, vb[w], vd_out[w], nj)
            if why:
                bad.append(f"lane {w} (vB={vb[w]:08x}): got {vd_out[w]:08x}: {why}")
            continue
        word, alt = want[w]
        if vd_out[w] == word:
            continue
        if alt is not None and vd_out[w] == alt:
            ambiguous = True
            continue
        bad.append(
            f"lane {w} (vA={va[w]:08x} vB={vb[w]:08x} vC={vc[w]:08x}): "
            f"want {word:08x}, got {vd_out[w]:08x}"
        )
    if record:
        # Compare CR6 against actual delivered lane words (which equal expected).
        if base == "vcmpbfp":
            cr6 = 0x2 if all(w == 0 for w in vd_out) else 0
        else:
            cr6 = (0x8 if all(w == 0xFFFFFFFF for w in vd_out) else 0) | (
                0x2 if all(w == 0 for w in vd_out) else 0
            )
        if ((cr_out >> 4) & 0xF) != cr6:
            bad.append(f"CR6: want {cr6:x}, got {(cr_out >> 4) & 0xF:x}")
        if (cr_out & ~0xF0) != (cr_in & ~0xF0):
            bad.append(f"CR outside CR6 changed: in={cr_in:08x} out={cr_out:08x}")
    elif cr_out != cr_in:
        bad.append(f"CR changed on non-record form: in={cr_in:08x} out={cr_out:08x}")
    return bad, ambiguous


# ---------------------------------------------------------------------------
# Binary64 / Scalar fres & frsqrte rules (32-bit PowerPC PEM)
# ---------------------------------------------------------------------------

F64_SIGN = 1 << 63
F64_QUIET = 1 << 51
F64_INF = 0x7FF0000000000000
F64_DNAN = 0x7FF8000000000000
F64_LOW29 = (1 << 29) - 1
F64_FLT_MAX = Fraction(((1 << 24) - 1) << 104)
F64_FLT_MAX_BITS = 0x47EFFFFFE0000000
F64_FLT_MIN = Fraction(1, 1 << 126)
F64_DBL_MIN = Fraction(1, 1 << 1022)
F64_STEP = Fraction(1, 1 << 149)

FPSCR_FX = 1 << 31
FPSCR_FEX = 1 << 30
FPSCR_VX = 1 << 29
FPSCR_OX = 1 << 28
FPSCR_UX = 1 << 27
FPSCR_ZX = 1 << 26
FPSCR_XX = 1 << 25
FPSCR_VXSNAN = 1 << 24
FPSCR_VXSQRT = 1 << 9
FPSCR_VXALL = 0x01F80700
FPSCR_STICKY = FPSCR_OX | FPSCR_UX | FPSCR_ZX | FPSCR_XX | FPSCR_VXALL
FPSCR_FR_FI = (1 << 18) | (1 << 17)
FPSCR_FPRF_MASK = 0x1F << 12
FPSCR_VE = 0x80
FPSCR_OE = 0x40
FPSCR_UE = 0x20
FPSCR_ZE = 0x10
FPSCR_XE = 0x08

FPRF_CLASS = {
    "qnan": 0x11, "-inf": 0x09, "-norm": 0x08, "-den": 0x18, "-zero": 0x12,
    "+zero": 0x02, "+den": 0x14, "+norm": 0x04, "+inf": 0x05,
}


def f64_isnan(u):
    return (u & ~F64_SIGN) > F64_INF


def f64_issnan(u):
    return f64_isnan(u) and not (u & F64_QUIET)


def f64_isinf(u):
    return (u & ~F64_SIGN) == F64_INF


def f64_iszero(u):
    return (u & ~F64_SIGN) == 0


def f64_value(u):
    """Exact rational value of a finite IEEE binary64 word."""
    e = (u >> 52) & 0x7FF
    m = u & ((1 << 52) - 1)
    v = Fraction(m, 1 << 1074) if e == 0 else Fraction(m | (1 << 52)) * (Fraction(2) ** (e - 1075))
    return -v if (u & F64_SIGN) else v


def _f64_exponent(a):
    e = a.numerator.bit_length() - a.denominator.bit_length()
    return e - 1 if (Fraction(2) ** e) > a else e


def f64_is_single(u):
    if f64_isnan(u):
        return not (u & F64_LOW29)
    if f64_isinf(u) or f64_iszero(u):
        return True
    a = abs(f64_value(u))
    if a > F64_FLT_MAX:
        return False
    return (a / (Fraction(2) ** (max(_f64_exponent(a), -126) - 23))).denominator == 1


def f64_classify(u, single):
    s = "-" if (u & F64_SIGN) else "+"
    if f64_isnan(u):
        return "qnan"
    if f64_isinf(u):
        return s + "inf"
    if f64_iszero(u):
        return s + "zero"
    return s + ("den" if abs(f64_value(u)) < (F64_FLT_MIN if single else F64_DBL_MIN) else "norm")


def f64_overflow_result(neg, rn):
    to_inf = (rn == 0) or (rn == 2 and not neg) or (rn == 3 and neg)
    return (F64_SIGN if neg else 0) | (F64_INF if to_inf else F64_FLT_MAX_BITS)


def scalar_estimate_expect(name, frb_in, fpscr_in, check_exceptions=False):
    """Return PEM expectations for fres / frsqrte under frB and FPSCR."""
    fres = name == "fres"
    out = {"exc": 0, "may": 0, "result": None, "scaled": None}
    neg = bool(frb_in & F64_SIGN)
    if f64_isnan(frb_in):
        q = frb_in | F64_QUIET
        if f64_issnan(frb_in):
            out["exc"] = FPSCR_VXSNAN
            if check_exceptions and (fpscr_in & FPSCR_VE):
                return out
        out["result"] = ({q, q & ~F64_LOW29} if fres else {q}, "qnan")
        return out
    if f64_iszero(frb_in):
        out["exc"] = FPSCR_ZX
        if not (check_exceptions and (fpscr_in & FPSCR_ZE)):
            out["result"] = ({(frb_in & F64_SIGN) | F64_INF}, "-inf" if neg else "+inf")
        return out
    if not fres and neg:
        out["exc"] = FPSCR_VXSQRT
        if not (check_exceptions and (fpscr_in & FPSCR_VE)):
            out["result"] = ({F64_DNAN}, "qnan")
        return out
    if f64_isinf(frb_in):
        out["result"] = ({frb_in & F64_SIGN}, "-zero" if neg else "+zero")
        return out

    x = f64_value(frb_in)
    if not fres:
        lo, hi = Fraction(31, 32) ** 2, Fraction(33, 32) ** 2

        def ok_rsqrt(u):
            if (u & F64_SIGN) or f64_isnan(u) or f64_isinf(u) or f64_iszero(u):
                return False
            return lo <= (f64_value(u) ** 2) * x <= hi

        out["result"] = (ok_rsqrt, False)
        return out

    r = Fraction(1) / x
    ar = abs(r)
    ox_must = ar * Fraction(255, 256) >= (1 << 128)
    ox_may = ar * Fraction(257, 256) > F64_FLT_MAX
    tiny_may = ar * Fraction(255, 256) < F64_FLT_MIN
    if check_exceptions and ox_may and (fpscr_in & FPSCR_OE):
        out["scaled"] = "overflow with OE set"
        return out
    if check_exceptions and tiny_may and (fpscr_in & FPSCR_UE):
        out["scaled"] = "underflow with UE set"
        return out
    over = f64_overflow_result(neg, fpscr_in & 3)
    slack = F64_STEP if tiny_may else Fraction(0)

    def ok_fres(u):
        if f64_isnan(u) or bool(u & F64_SIGN) != neg or not f64_is_single(u):
            return False
        if ox_must:
            return u == over
        if f64_isinf(u):
            return ox_may and u == over
        return abs(f64_value(u) - r) <= (ar / 256) + slack

    out["result"] = (ok_fres, True)
    if ox_must:
        out["exc"] |= FPSCR_OX
    if ox_may:
        out["may"] |= FPSCR_OX
    if tiny_may:
        out["may"] |= FPSCR_UX
    return out


def check_scalar_estimate_case(name, op_word, frb_in, fpscr_in, cr_in,
                               frd_out, fpscr_out, cr_out,
                               frd_in=0, check_exceptions=False):
    """Validate scalar fres/frsqrte output, FPSCR, and CR against the PEM.

    When check_exceptions=False (SheepStation's PPC_ENABLE_FPU_EXCEPTIONS=0
    default build), sticky exception bits (FX/FEX/VX/OX/UX/ZX/XX/VXSNAN/VXSQRT)
    and VE/ZE result suppression are intentionally omitted while FPRF, RN,
    control bits, and CR1 are strictly checked.
    """
    if name not in ("fres", "frsqrte"):
        raise ValueError(f"unsupported scalar estimate op {name!r}")
    rc = op_word & 1
    e = scalar_estimate_expect(name, frb_in, fpscr_in, check_exceptions=check_exceptions)
    if e["scaled"]:
        return []
    bad = []
    res = e["result"]
    exc, may = e["exc"], e["may"]
    if res is None:
        if frd_out != frd_in:
            bad.append(f"frD {frd_out:016x}, want unchanged {frd_in:016x}")
        if (fpscr_out ^ fpscr_in) & FPSCR_FPRF_MASK:
            bad.append("FPRF changed on suppressed result")
    else:
        allowed_or_fn, is_single = res
        if isinstance(allowed_or_fn, set):
            if frd_out not in allowed_or_fn:
                wants = " or ".join(f"{w:016x}" for w in sorted(allowed_or_fn))
                bad.append(f"frD {frd_out:016x}, want {wants}")
            want_fprf = FPRF_CLASS[is_single]
        else:
            if not allowed_or_fn(frd_out):
                bad.append(f"frD {frd_out:016x} outside PEM estimate bound")
            want_fprf = FPRF_CLASS[f64_classify(frd_out, is_single)]
            if name == "fres" and f64_isinf(frd_out):
                exc |= FPSCR_OX
        got_fprf = (fpscr_out & FPSCR_FPRF_MASK) >> 12
        if got_fprf != want_fprf:
            bad.append(f"FPRF {got_fprf:02x}, want {want_fprf:02x}")

    if check_exceptions:
        raised = fpscr_out & ~fpscr_in
        if name == "fres" and (raised & (FPSCR_OX | FPSCR_UX)):
            may |= FPSCR_XX
        must = (fpscr_in | exc) & FPSCR_STICKY
        got_sticky = fpscr_out & FPSCR_STICKY
        if got_sticky & ~(must | may):
            bad.append(f"unexpected sticky FPSCR bits {got_sticky & ~(must | may):08x}")
        if must & ~got_sticky:
            bad.append(f"missing sticky FPSCR bits {must & ~got_sticky:08x}")
        if bool(fpscr_out & FPSCR_FX) != bool((fpscr_in & FPSCR_FX) or (got_sticky & ~fpscr_in)):
            bad.append(f"FPSCR[FX]={int(bool(fpscr_out & FPSCR_FX))}")
        if bool(fpscr_out & FPSCR_VX) != bool(fpscr_out & FPSCR_VXALL):
            bad.append(f"FPSCR[VX]={int(bool(fpscr_out & FPSCR_VX))}")
        enabled = (
            (bool(fpscr_out & FPSCR_VX) and bool(fpscr_out & FPSCR_VE))
            or (bool(fpscr_out & FPSCR_OX) and bool(fpscr_out & FPSCR_OE))
            or (bool(fpscr_out & FPSCR_UX) and bool(fpscr_out & FPSCR_UE))
            or (bool(fpscr_out & FPSCR_ZX) and bool(fpscr_out & FPSCR_ZE))
            or (bool(fpscr_out & FPSCR_XX) and bool(fpscr_out & FPSCR_XE))
        )
        if bool(fpscr_out & FPSCR_FEX) != enabled:
            bad.append(f"FPSCR[FEX]={int(bool(fpscr_out & FPSCR_FEX))}")
        others = ~(FPSCR_STICKY | FPSCR_FX | FPSCR_FEX | FPSCR_VX | FPSCR_FR_FI | FPSCR_FPRF_MASK) & 0xFFFFFFFF
        if (fpscr_out ^ fpscr_in) & others:
            bad.append(f"FPSCR bits {(fpscr_out ^ fpscr_in) & others:08x} changed")
    else:
        # With PPC_ENABLE_FPU_EXCEPTIONS=0, sticky exception bits are not raised;
        # RN, control bits, and seeded bits outside FPRF/FR/FI remain unchanged.
        others = ~(FPSCR_FR_FI | FPSCR_FPRF_MASK) & 0xFFFFFFFF
        if (fpscr_out ^ fpscr_in) & others:
            bad.append(f"FPSCR bits {(fpscr_out ^ fpscr_in) & others:08x} changed")

    if rc:
        want_cr = (cr_in & ~0x0F000000) | ((fpscr_out >> 4) & 0x0F000000)
        if cr_out != want_cr:
            bad.append(f"CR {cr_out:08x}, want {want_cr:08x}")
    elif cr_out != cr_in:
        bad.append(f"CR changed on non-record form: in={cr_in:08x} out={cr_out:08x}")
    return bad
