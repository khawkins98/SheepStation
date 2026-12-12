/*
 *  ppc_encode.h - compile-time PowerPC instruction encoders for the few idioms the
 *  emulator compares guest code against (the NanoKernel's low-memory exception stubs and
 *  handler entry prefixes in sc_sprg3_route.h and vec_unavailable_nk.h).
 *
 *  WHY. Those checks need the exact 32-bit words of short, architecturally fixed
 *  sequences. Writing them as hex literals reads like copied ROM data; this project does
 *  not commit ROM bytes, dumps or listings (CONTRIBUTING.md "Public safety"). Assembling
 *  them here from mnemonics and register/SPR fields keeps the source a statement of the
 *  instruction, checkable against the PowerPC Programming Environments Manual (PEM)
 *  rather than against any ROM.
 *
 *  BOUNDS. Only the forms those callers need, big-endian 32-bit encodings, no operand
 *  range checking beyond masking each field to its PEM width. Not an assembler: add a form
 *  only with a self-test below.
 *
 *  C++11 constexpr (single-return functions), because one fixture that includes
 *  vec_unavailable_nk.h still builds as C++11.
 */
#ifndef NS_PPC_ENCODE_H
#define NS_PPC_ENCODE_H

#include <stdint.h>

namespace ppc_encode {

/* PEM field layout, bit 0 = MSB: primary opcode 0-5, rD/rS 6-10, rA 11-15, rB 11-20 area,
 * extended opcode 21-30, Rc/LK 31. Shifts below are 31 minus the field's last bit. */
constexpr uint32_t primary(uint32_t op) { return (op & 0x3fu) << 26; }
constexpr uint32_t rt(uint32_t r) { return (r & 0x1fu) << 21; }
constexpr uint32_t ra(uint32_t r) { return (r & 0x1fu) << 16; }
constexpr uint32_t xo10(uint32_t xo) { return (xo & 0x3ffu) << 1; }

/* D-form: op rT,D(rA) / op rT,rA,SIMM. */
constexpr uint32_t dform(uint32_t op, uint32_t t, uint32_t a, int32_t d)
{
	return primary(op) | rt(t) | ra(a) | ((uint32_t)d & 0xffffu);
}
constexpr uint32_t lwz(uint32_t t, int32_t d, uint32_t a) { return dform(32, t, a, d); }
constexpr uint32_t stw(uint32_t s, int32_t d, uint32_t a) { return dform(36, s, a, d); }
constexpr uint32_t addi(uint32_t t, uint32_t a, int32_t simm) { return dform(14, t, a, simm); }
/* oris rA,rS,UIMM: rS sits in the rT slot. */
constexpr uint32_t oris(uint32_t a, uint32_t s, uint32_t uimm) { return dform(25, s, a, (int32_t)uimm); }
constexpr uint32_t ori(uint32_t a, uint32_t s, uint32_t uimm) { return dform(24, s, a, (int32_t)uimm); }
/* lis rD,SIMM = addis rD,0,SIMM. */
constexpr uint32_t lis(uint32_t t, uint32_t simm) { return dform(15, t, 0, (int32_t)simm); }
/* cmpwi crfD,rA,SIMM = cmpi crfD,L=0,rA,SIMM: crfD in bits 6-8. */
constexpr uint32_t cmpwi(uint32_t crf, uint32_t a, int32_t simm)
{
	return primary(11) | ((crf & 7u) << 23) | ra(a) | ((uint32_t)simm & 0xffffu);
}

/* XFX-form mfspr/mtspr: the 10-bit SPR number is stored with its two 5-bit halves
 * swapped (PEM: spr[5-9] || spr[0-4]). */
constexpr uint32_t spr_field(uint32_t spr) { return ((spr & 0x1fu) << 16) | (((spr >> 5) & 0x1fu) << 11); }
constexpr uint32_t mfspr(uint32_t t, uint32_t spr) { return primary(31) | rt(t) | spr_field(spr) | xo10(339); }
constexpr uint32_t mtspr(uint32_t spr, uint32_t s) { return primary(31) | rt(s) | spr_field(spr) | xo10(467); }
enum : uint32_t { SPR_LR = 8, SPR_SRR0 = 26, SPR_SRR1 = 27, SPR_SPRG0 = 272 };
constexpr uint32_t mflr(uint32_t t) { return mfspr(t, SPR_LR); }
constexpr uint32_t mtlr(uint32_t s) { return mtspr(SPR_LR, s); }
constexpr uint32_t mfsprg(uint32_t t, uint32_t n) { return mfspr(t, SPR_SPRG0 + (n & 3u)); }
constexpr uint32_t mtsprg(uint32_t n, uint32_t s) { return mtspr(SPR_SPRG0 + (n & 3u), s); }
constexpr uint32_t mfsrr1(uint32_t t) { return mfspr(t, SPR_SRR1); }
constexpr uint32_t mtsrr1(uint32_t s) { return mtspr(SPR_SRR1, s); }
constexpr uint32_t mfcr(uint32_t t) { return primary(31) | rt(t) | xo10(19); }
/* X-form mfmsr rD (XO 83) and or rA,rS,rB (XO 444; rS in the rT slot); mr is or rA,rS,rS.
 * Used by guest_vec_route.h's test fixture handlers, not by any comparison. */
constexpr uint32_t mfmsr(uint32_t t) { return primary(31) | rt(t) | xo10(83); }
constexpr uint32_t rb(uint32_t r) { return (r & 0x1fu) << 11; }
constexpr uint32_t or_(uint32_t a, uint32_t s, uint32_t b) { return primary(31) | rt(s) | ra(a) | rb(b) | xo10(444); }
constexpr uint32_t mr(uint32_t a, uint32_t s) { return or_(a, s, s); }
enum : uint32_t { SPR_DSISR = 18, SPR_DAR = 19 };

/* XL-form: bclr BO=0b10100 (branch always), BI=0; rfi. */
constexpr uint32_t bclr(uint32_t bo, uint32_t bi, uint32_t lk)
{
	return primary(19) | rt(bo) | ra(bi) | xo10(16) | (lk & 1u);
}
constexpr uint32_t blr() { return bclr(20, 0, 0); }
constexpr uint32_t blrl() { return bclr(20, 0, 1); }
constexpr uint32_t rfi() { return primary(19) | xo10(50); }

/* I-form b: relative, AA=0, LK=0; the displacement is a byte offset, word-aligned. */
constexpr uint32_t b(int32_t disp) { return primary(18) | ((uint32_t)disp & 0x03fffffcu); }
constexpr bool is_plain_b(uint32_t w) { return (w >> 26) == 18u && (w & 3u) == 0u; }

/* Field extraction, used only by the self-tests: an independent reading of the layout. */
constexpr uint32_t x_primary(uint32_t w) { return w >> 26; }
constexpr uint32_t x_rt(uint32_t w) { return (w >> 21) & 0x1fu; }
constexpr uint32_t x_ra(uint32_t w) { return (w >> 16) & 0x1fu; }
constexpr uint32_t x_xo10(uint32_t w) { return (w >> 1) & 0x3ffu; }
constexpr uint32_t x_spr(uint32_t w) { return ((w >> 16) & 0x1fu) | (((w >> 11) & 0x1fu) << 5); }
constexpr int32_t x_d(uint32_t w) { return (int32_t)(int16_t)(w & 0xffffu); }

/* Self-tests. Textbook ABI idioms (function return and the standard prologue's link-
 * register save), not ROM data: */
static_assert(blr() == 0x4e800020u, "blr");
static_assert(mflr(0) == 0x7c0802a6u, "mflr r0");
static_assert(mtlr(0) == 0x7c0803a6u, "mtlr r0");
static_assert(stw(0, 8, 1) == 0x90010008u, "stw r0,8(r1)");
static_assert(mfspr(0, 287) == 0x7c1f42a6u, "mfpvr r0 (mfspr r0,287): SPR halves swapped");
/* Round trips through the independent extractors. */
static_assert(x_primary(mtsprg(1, 1)) == 31 && x_xo10(mtsprg(1, 1)) == 467 &&
              x_spr(mtsprg(1, 1)) == 273 && x_rt(mtsprg(1, 1)) == 1, "mtsprg1 r1");
static_assert(x_xo10(mfsprg(1, 3)) == 339 && x_spr(mfsprg(1, 3)) == 275, "mfsprg3 r1");
static_assert(x_spr(mfsrr1(1)) == 27 && x_spr(mtsrr1(1)) == 27, "srr1");
static_assert(x_primary(lwz(1, 0x30, 1)) == 32 && x_rt(lwz(1, 0x30, 1)) == 1 &&
              x_ra(lwz(1, 0x30, 1)) == 1 && x_d(lwz(1, 0x30, 1)) == 0x30, "lwz");
static_assert(x_d(stw(8, -0x280, 1)) == -0x280 && x_primary(stw(8, -0x280, 1)) == 36, "stw");
static_assert(x_primary(addi(11, 11, 1)) == 14 && x_d(addi(11, 11, 1)) == 1, "addi");
static_assert(x_primary(oris(1, 1, 0x200)) == 25 && (oris(1, 1, 0x200) & 0xffffu) == 0x200, "oris");
static_assert(x_primary(cmpwi(0, 8, 0xf20)) == 11 && x_ra(cmpwi(0, 8, 0xf20)) == 8 &&
              ((cmpwi(0, 8, 0xf20) >> 21) & 1u) == 0, "cmpwi (L=0)");
static_assert(x_primary(mfmsr(24)) == 31 && x_rt(mfmsr(24)) == 24 && x_xo10(mfmsr(24)) == 83, "mfmsr");
static_assert(x_xo10(mfcr(13)) == 19 && x_rt(mfcr(13)) == 13, "mfcr");
/* Textbook idioms: `mr r31,r1` (frame pointer copy) and `mfmsr r0`. */
static_assert(mr(31, 1) == 0x7c3f0b78u, "mr r31,r1");
static_assert(lis(3, 0x1234) == 0x3c601234u && ori(3, 3, 0x5678) == 0x60635678u, "lis/ori");
static_assert(mfmsr(0) == 0x7c0000a6u, "mfmsr r0");
static_assert(x_spr(mfspr(3, SPR_DAR)) == 19 && x_spr(mfspr(3, SPR_DSISR)) == 18, "dar/dsisr");
static_assert(blrl() == (blr() | 1u) && x_xo10(blrl()) == 16, "blrl");
static_assert(x_primary(rfi()) == 19 && x_xo10(rfi()) == 50, "rfi");
static_assert(is_plain_b(b(8)) && (b(8) & 0x03fffffcu) == 8u && b(-4) == (primary(18) | 0x03fffffcu), "b");

} // namespace ppc_encode

#endif /* NS_PPC_ENCODE_H */
