#!/usr/bin/env python3
# gen-altivec-vectors.py — generate AltiVec test-jit vectors for jit-test/run.sh.
#
# TWO TRAPS THIS FILE EXISTS TO AVOID (both hit real shipped vectors, 2026-06-04):
#
# 1. VX-FORM XO IS UNSHIFTED. Unlike X-form/A-form (where XO sits at bits 21-30
#    and is emitted as xo<<1), VX-form AltiVec ops put an 11-bit XO at bits 21-31
#    with NO shift. An earlier batch shifted it (xo<<1) → every op decoded to an
#    illegal/no-op, left vD untouched, and "passed" the harness vacuously because
#    the result GPR stayed 0 in both interpreter and JIT (0==0).
#
# 2. RESULT MUST REACH A GPR, AND OPERANDS MUST EXERCISE THE OP. REGDUMP captures
#    GPRs only. So: op into v2 -> stvx v2 to memory -> lwz a result word into r5.
#    AND for splats, the source vector needs DISTINCT per-lane bytes (load via lvx
#    from a 00,01,..,0F memory pattern) — splat-immediate (vspltisb) makes all
#    lanes identical, so the splat INDEX would not be tested.
#
# Verify every generated vector with `make test-jit` (it diffs JIT vs the
# interpreter). A failure is either a construction bug OR a real JIT divergence.

from decimal import Decimal, localcontext
from fractions import Fraction
import struct


def lis(r,i):  return 0x3C000000|(r<<21)|(i&0xFFFF)
def ori(r,i):  return 0x60000000|(r<<21)|(r<<16)|(i&0xFFFF)        # ori r,r,imm
def li(r,i):   return 0x38000000|(r<<21)|(i&0xFFFF)
def addi(r,a,i):return 0x38000000|(r<<21)|(a<<16)|(i&0xFFFF)
def stw(r,d,a):return 0x90000000|(r<<21)|(a<<16)|(d&0xFFFF)
def lwz(r,d,a):return 0x80000000|(r<<21)|(a<<16)|(d&0xFFFF)
def lvx(v,a,b):return 0x7C000000|(v<<21)|(a<<16)|(b<<11)|(103<<1)  # X-form: XO<<1
def lvxl(v,a,b):return 0x7C000000|(v<<21)|(a<<16)|(b<<11)|(359<<1)
def lvsl(v,a,b):return 0x7C000000|(v<<21)|(a<<16)|(b<<11)|(6<<1)
def lvsr(v,a,b):return 0x7C000000|(v<<21)|(a<<16)|(b<<11)|(38<<1)
def stvx(v,a,b):return 0x7C000000|(v<<21)|(a<<16)|(b<<11)|(231<<1)
def stvxl(v,a,b):return 0x7C000000|(v<<21)|(a<<16)|(b<<11)|(487<<1)
def branch_rel(d): return 0x48000000|(d&0x03FFFFFC)  # unconditional relative branch
def vx(vD,fA,fB,xo): return (4<<26)|(vD<<21)|(fA<<16)|(fB<<11)|xo  # VX-form: XO UNSHIFTED
def va(vD,vA,vB,vC,xo): return (4<<26)|(vD<<21)|(vA<<16)|(vB<<11)|(vC<<6)|xo  # VA-form
def H(w): return "%08X"%(w&0xFFFFFFFF)

# VSCR lives in word 3 of the vector moved by mtvscr/mfvscr.  Read it into GPR5
# so the differential harness and its explicit oracle can see the architectural
# status bit, not just a correctly saturated vector result.
def mtvscr(vB): return vx(0,0,vB,1604)
def mfvscr(vD): return vx(vD,0,0,1540)

OFF=0x600  # 16-byte aligned scratch slot under the (seeded) r1
def load_pattern(vT, base):  # vT.bytes = base, base+1, ..., base+15 (distinct lanes)
    out=[]
    for k in range(0,16,4):
        out += [lis(3, ((base+k)<<8)|(base+k+1)),
                ori(3, ((base+k+2)<<8)|(base+k+3)),
                stw(3, OFF+k, 1)]
    return out + [li(3,OFF), lvx(vT,1,3)]
def load_distinct(vT):  # vT.bytes = 00,01,02,...,0F (so splat index is testable)
    return load_pattern(vT, 0x00)
def seed_bytes(bs):  # write bs[0..15] to the aligned scratch slot
    out=[]
    for k in range(0,16,4):
        out += [lis(3,(bs[k]<<8)|bs[k+1]), ori(3,(bs[k+2]<<8)|bs[k+3]), stw(3,OFF+k,1)]
    return out
def load_bytes(vT, bs):  # vT.bytes = bs[0..15] (arbitrary; for non-linear operands)
    return seed_bytes(bs) + [li(3,OFF), lvx(vT,1,3)]
def set_vscr(value):
    return load_bytes(4, [0]*12 + [(value>>24)&0xFF, (value>>16)&0xFF,
                                    (value>>8)&0xFF, value&0xFF]) + [mtvscr(4)]
def grab_vscr():
    return [mfvscr(2), li(3,OFF), stvx(2,1,3), lwz(5,OFF+12,1)]
# NJ vectors retain two independent observations: GPR5 receives the complete
# VSCR word after the operation; GPR6 receives v2's first result word.  Keeping
# them in separate vectors and slots prevents mfvscr from overwriting the data
# being checked.
def grab_vscr_and_result():
    return [mfvscr(5), li(3,OFF+0x20), stvx(5,1,3), lwz(5,OFF+0x2C,1),
            li(3,OFF+0x30), stvx(2,1,3), lwz(6,OFF+0x30,1)]
# NJ estimate/minmax vectors retain VSCR in r5 and all four selected lanes in
# r6-r9. A one-lane readback could hide a lane-local flush omission or control
# regression in the remaining lanes.
def grab_vscr_and_result4():
    return [mfvscr(5), li(3,OFF+0x20), stvx(5,1,3), lwz(5,OFF+0x2C,1),
            li(3,OFF+0x30), stvx(2,1,3), lwz(6,OFF+0x30,1),
            lwz(7,OFF+0x34,1), lwz(8,OFF+0x38,1), lwz(9,OFF+0x3C,1)]
# Boundary-crossing operand pair for add/sub/avg saturation tests: per-lane values straddle
# signed (0x7F/0x80) and unsigned (0x00/0xFF) limits with VARYING differences, so subtraction
# is not a constant (load_pattern's linear slope makes a-b uniform -> vacuous).
_SAT_A=[0x7F,0x80,0x01,0xFF,0x40,0xC0,0x10,0x90, 0x7E,0x81,0x02,0xFE,0x41,0xC1,0x11,0x91]
_SAT_B=[0x01,0x80,0xFF,0x02,0xC0,0x40,0x90,0x10, 0x02,0x7F,0xFE,0x03,0xC1,0x41,0x91,0x11]
def satop(xo): return load_bytes(1,_SAT_A)+load_bytes(3,_SAT_B)+[vx(2,1,3,xo)]+grab()
def vspltisb(vT,simm): return vx(vT, simm&0x1F, 0, 780)
def grab(): return [li(3,OFF), stvx(2,1,3), lwz(5,OFF,1)]  # set r3=OFF, store v2, result word -> r5
def grab4(): return [li(3,OFF), stvx(2,1,3), lwz(5,OFF,1), lwz(6,OFF+4,1), lwz(7,OFF+8,1), lwz(8,OFF+12,1)]
                                                            # store v2, ALL 4 result words -> r5,r6,r7,r8
                                                            # (permute needs full 16-byte capture: a
                                                            #  per-word byte-reversal bug hides in bytes a
                                                            #  single-word grab() never reads)
                                                            # (li here makes grab self-contained — do NOT
                                                            # rely on a prior li, or arith kernels stvx to
                                                            # the wrong address and go vacuous)
# Two-distinct-operand vector op: vA=v1=00..0F, vB=v3=10..1F, vD=v2 (grab stores v2).
# Distinct lanes so a wrong element-select / A<->B swap can't pass coincidentally.
def merge2(xo): return load_pattern(1,0x00)+load_pattern(3,0x10)+[vx(2,1,3,xo)]+grab()
# Variable shift/rotate: vA=v1=data, vB=v3=per-element shift amount, vD=v2.
# Strong operands per the 2026-06-06 hunt: high-bit data (distinguishes logical from
# arithmetic right shift) + per-lane amounts 0..15 (>=8 exercises AltiVec's mod-width
# masking, which a raw NEON shift lacks). Byte ops are byte-order-safe (each lane
# independent); halfword/word variants need ev_mixed-aware operands — not added yet.
def shift2(xo, dbase, abase): return load_pattern(1,dbase)+load_pattern(3,abase)+[vx(2,1,3,xo)]+grab()

PASS=[]   # vectors that pass make test-jit (committed to run.sh)
BUG=[]    # vectors that expose a CONFIRMED JIT divergence (NOT committed; kept as repro)
def p(n,w,c): PASS.append((n," ".join(H(x) for x in w),c))
def b(n,w,c): BUG.append((n," ".join(H(x) for x in w),c))

p("av_lvsl_7", [li(3,OFF+7),lvsl(2,1,3)]+grab4(),
  "lvsl: EA low nibble 7 produces bytes 07..16 in ev_mixed storage")
p("av_lvsl_15_ra0", [addi(3,1,OFF+15),lvsl(2,0,3)]+grab4(),
  "lvsl: rA=0, EA low nibble 15 produces bytes 0F..1E")
p("av_lvsr_7", [li(3,OFF+7),lvsr(2,1,3)]+grab4(),
  "lvsr: EA low nibble 7 starts at 16-7 and produces bytes 09..18")
p("av_lvsr_15_ra0", [addi(3,1,OFF+15),lvsr(2,0,3)]+grab4(),
  "lvsr: rA=0, EA low nibble 15 produces bytes 01..10")

# --- native vector memory: alignment, rA==0, and cache-hint aliases ---
_VMEM=[0x01,0x23,0x45,0x67, 0x89,0xAB,0xCD,0xEF,
       0x10,0x32,0x54,0x76, 0x98,0xBA,0xDC,0xFE]
p("av_lvx_unaligned_ra0",
  seed_bytes(_VMEM)+[addi(3,1,OFF+13),lvx(2,0,3)]+grab4(),
  "lvx: rA=0 and unaligned EA align down to the seeded 16-byte vector")
p("av_lvxl_unaligned",
  seed_bytes(_VMEM)+[li(3,OFF+9),lvxl(2,1,3)]+grab4(),
  "lvxl cache-hint alias: unaligned indexed load matches lvx")
p("av_stvx_unaligned",
  load_bytes(2,_VMEM)+[li(3,OFF+0x2B),stvx(2,1,3),
  lwz(5,OFF+0x20,1),lwz(6,OFF+0x24,1),lwz(7,OFF+0x28,1),lwz(8,OFF+0x2C,1)],
  "stvx: unaligned EA aligns down; scalar loads expose all four stored words")
p("av_stvxl_unaligned_ra0",
  load_bytes(2,_VMEM)+[addi(3,1,OFF+0x4F),stvxl(2,0,3),
  lwz(5,OFF+0x40,1),lwz(6,OFF+0x44,1),lwz(7,OFF+0x48,1),lwz(8,OFF+0x4C,1)],
  "stvxl cache-hint alias: rA=0 and unaligned EA match stvx")

# --- passing: word splat + integer multiplies ---
p("av_vspltw_0", load_distinct(1)+[vx(2,0,1,652)]+grab(), "vspltw v2,v1,0 -> 0x00010203")
p("av_vspltw_2", load_distinct(1)+[vx(2,2,1,652)]+grab(), "vspltw v2,v1,2 -> 0x08090A0B")
p("av_vspltb_0",  load_distinct(1)+[vx(2,0,1,524)] +grab(), "vspltb v2,v1,0  -> 0x00000000 (ev_mixed remap)")
p("av_vspltb_3",  load_distinct(1)+[vx(2,3,1,524)] +grab(), "vspltb v2,v1,3  -> 0x03030303")
p("av_vspltb_15", load_distinct(1)+[vx(2,15,1,524)]+grab(), "vspltb v2,v1,15 -> 0x0F0F0F0F")
p("av_vsplth_0",  load_distinct(1)+[vx(2,0,1,588)] +grab(), "vsplth v2,v1,0  -> 0x00010001")
p("av_vsplth_3",  load_distinct(1)+[vx(2,3,1,588)] +grab(), "vsplth v2,v1,3  -> 0x06070607")
p("av_vsplth_7",  load_distinct(1)+[vx(2,7,1,588)] +grab(), "vsplth v2,v1,7  -> 0x0E0F0E0F")

# --- arithmetic / logical / compare: distinct, carry-inducing word operands.
# Byte-uniform splats made every word a byteswap palindrome and grab() observed only
# lane 0, so a lane permutation or per-word byte reversal could agree accidentally.
# These four lanes cover carry/no-carry, signed extrema, and alternating min/max winners;
# grab4() makes every lane observable in the differential REGDUMP.
_WORD_A=[0x7F,0xFF,0xFF,0xFF, 0x80,0x00,0x00,0x00,
         0x12,0x34,0x56,0x78, 0xFF,0xFF,0xFF,0xFF]
_WORD_B=[0x00,0x00,0x00,0x01, 0xFF,0xFF,0xFF,0xFF,
         0xFE,0xDC,0xBA,0x98, 0x00,0x00,0x00,0x02]
def word2(xo): return load_bytes(0,_WORD_A)+load_bytes(1,_WORD_B)+[vx(2,0,1,xo)]+grab4()
p("av_vadduwm", word2(128),  "vadduwm: distinct lanes exercise modular carry and word order")
p("av_vsubuwm", word2(1152), "vsubuwm: distinct lanes exercise modular borrow and word order")
p("av_vand",    word2(1028), "vand: distinct non-palindrome words expose byte/lane order")
p("av_vor",     word2(1156), "vor: distinct non-palindrome words expose byte/lane order")
p("av_vxor",    word2(1220), "vxor: distinct non-palindrome words expose byte/lane order")
p("av_vnor",    word2(1284), "vnor: distinct non-palindrome words expose byte/lane order")
p("av_vmaxsw",  word2(386),  "vmaxsw: signed winners alternate between vA and vB")
p("av_vminsw",  word2(898),  "vminsw: signed winners alternate between vA and vB")
# NXP ALTIVECPEM Table 4-7: vector FP min/max are sign-sensitive for zero.
# The four lanes cover ++, --, +-, and -+ zero pairs, exposing every result.
_FP_ZERO_A=[0x00,0x00,0x00,0x00, 0x80,0x00,0x00,0x00,
            0x00,0x00,0x00,0x00, 0x80,0x00,0x00,0x00]
_FP_ZERO_B=[0x00,0x00,0x00,0x00, 0x80,0x00,0x00,0x00,
            0x80,0x00,0x00,0x00, 0x00,0x00,0x00,0x00]
def fp_zero_minmax(xo): return load_bytes(1,_FP_ZERO_A)+load_bytes(3,_FP_ZERO_B)+[vx(2,1,3,xo)]+grab4()
p("av_vmaxfp_signed_zero", fp_zero_minmax(1034), "vmaxfp: signed-zero pairs ++,--,+-,-+ -> +0,-0,+0,+0")
p("av_vminfp_signed_zero", fp_zero_minmax(1098), "vminfp: signed-zero pairs ++,--,+-,-+ -> +0,-0,-0,-0")
p("av_vcmpequw",[vspltisb(0,5),vx(2,0,0,134)]+grab(), "vcmpequw v2,v0,v0: equal -> 0xFFFFFFFF")

# --- even/odd unsigned BYTE multiplies (vmuloub/vmuleub) FIXED 2026-06-04: the old
# codegen emitted a non-widening MUL.8B and ignored ev_mixed even/odd selection.
# Fix (ppc-jit.cpp emit_vmul_byte): REV32.16B normalize -> UZP1/UZP2.16B select even/
# odd byte -> [U]MULL.8H widen -> REV32.8H output. DISTINCT operands (vA=00..0F,
# vB=10..1F) test BOTH the selection AND the widening: even-lane products like
# 0x0A*0x1A=260 (>255) would truncate under the old MUL.8B, so a non-widening op
# diverges visibly. Signed vmulosb/vmulesb use the same helper and have separate
# sign-crossing scored vectors below; keep both signednesses covered when changing it.
p("av_vmuloub", merge2(8),   "vmuloub v2,v1,v3: odd  unsigned byte multiply -> halfword products")
p("av_vmuleub", merge2(520), "vmuleub v2,v1,v3: even unsigned byte multiply -> halfword products")
# even/odd HALFWORD multiplies FIXED 2026-06-07 (ppc-jit.cpp emit_vmul_hword): REV32.8H normalize
# -> UZP1/2.8H even/odd select -> [SU]MULL.4S widen (16x16->32) -> word output (no normalize).
# Operands include high-bit-set halfwords (0x8000,0xFFFF,0x7FFF) so signed vs unsigned products
# DIFFER (non-vacuous signedness). vA={0002,8000,0003,FFFF,0004,7FFF,0005,0006}, vB={0003,0002,FFFE,0002,0010,0002,0007,0008}.
_MH_A=[0x00,0x02, 0x80,0x00, 0x00,0x03, 0xFF,0xFF, 0x00,0x04, 0x7F,0xFF, 0x00,0x05, 0x00,0x06]
_MH_B=[0x00,0x03, 0x00,0x02, 0xFF,0xFE, 0x00,0x02, 0x00,0x10, 0x00,0x02, 0x00,0x07, 0x00,0x08]
def mulhop(xo): return load_bytes(1,_MH_A)+load_bytes(3,_MH_B)+[vx(2,1,3,xo)]+grab()
p("av_vmulouh", mulhop(72),  "vmulouh: odd  unsigned halfword multiply -> word products (UMULL.4S)")
p("av_vmulosh", mulhop(328), "vmulosh: odd  signed   halfword multiply -> word products (SMULL.4S)")
p("av_vmuleuh", mulhop(584), "vmuleuh: even unsigned halfword multiply -> word products (UMULL.4S)")
p("av_vmulesh", mulhop(840), "vmulesh: even signed   halfword multiply -> word products (SMULL.4S)")

# vmsumuhm: for each output word, add vC.word to two adjacent unsigned
# halfword products, modulo 2^32. Use distinct halfwords, nonzero C lanes, and
# overflowing products so lane pairing, unsignedness, addend placement, and
# non-saturating wrap are all observable. The second vector aliases vD with vA;
# native code must load all three sources before storing the result.
_MSUM_A=[0x00,0x01, 0x00,0x02, 0x00,0x03, 0x00,0x04,
         0xFF,0xFF, 0x80,0x00, 0x12,0x34, 0xAB,0xCD]
_MSUM_B=[0x00,0x05, 0x00,0x06, 0x00,0x07, 0x00,0x08,
         0x00,0x02, 0x00,0x03, 0x01,0x00, 0x00,0x10]
_MSUM_C=[0x00,0x00,0x01,0x00, 0x00,0x00,0x02,0x00,
         0xFF,0xFF,0xFF,0xF0, 0x12,0x34,0x56,0x78]
p("av_vmsumuhm",
  load_bytes(1,_MSUM_A)+load_bytes(3,_MSUM_B)+load_bytes(4,_MSUM_C)+
  [va(2,1,3,4,38)]+grab4(),
  "vmsumuhm: adjacent unsigned halfword products + vC word, modulo 2^32")
p("av_vmsumuhm_alias",
  load_bytes(2,_MSUM_A)+load_bytes(3,_MSUM_B)+load_bytes(4,_MSUM_C)+
  [va(2,2,3,4,38)]+grab4(),
  "vmsumuhm: vD aliases vA; all inputs must be captured before store")

# vsldoi concatenates vA||vB and extracts 16 bytes at the immediate byte offset.
# Shift 5 crosses every ev_mixed 32-bit word boundary and the vA/vB boundary;
# full capture prevents a per-word reversal from hiding outside r5.
p("av_vsldoi_5",
  load_pattern(1,0x10)+load_pattern(3,0x80)+[va(2,1,3,5,44)]+grab4(),
  "vsldoi sh=5: vA||vB byte extract across word and source boundaries")
p("av_vsldoi_alias",
  load_pattern(1,0x10)+load_pattern(3,0x80)+[va(1,1,3,13,44), li(3,OFF),
  stvx(1,1,3), lwz(5,OFF,1), lwz(6,OFF+4,1), lwz(7,OFF+8,1), lwz(8,OFF+12,1)],
  "vsldoi sh=13: vD aliases vA and extract crosses into vB")

# --- ev_mixed element-order class: byte/halfword/word MERGES and the PACK.
# DISTINCT operands (vA=v1=00..0F, vB=v3=10..1F) so every output byte uniquely
# identifies its source element AND vA/vB ordering is tested — a self-operand vector
# (v1,v1) can rubber-stamp a wrong ZIP1<->ZIP2 / A<->B swap. The full 128-bit result
# (v2) is compared via the REGDUMP VR dump, so one all-distinct pattern is complete
# positional coverage for a permute.
# Byte/halfword merges FIXED 2026-06-04: ev_mixed-aware codegen (REV32.16B normalize ->
# ZIP1/ZIP2.{16B,8H} -> REV32.16B back; ppc-jit.cpp emit_vmrg). Verified xpass with
# distinct operands; promoted from quarantine to the scored gate.
p("av_vmrghb", merge2(12),  "vmrghb v2,v1,v3: high-byte merge (ev_mixed-normalized)")
p("av_vmrglb", merge2(268), "vmrglb v2,v1,v3: low-byte merge (ev_mixed-normalized)")
p("av_vmrghh", merge2(76),  "vmrghh v2,v1,v3: high-halfword merge (ev_mixed-normalized)")
p("av_vmrglh", merge2(332), "vmrglh v2,v1,v3: low-halfword merge (ev_mixed-normalized)")
# vmrghw/vmrglw FIXED 2026-06-04 (correct ZIP1.4S/ZIP2.4S; word_element is identity so
# no rev) — now on DISTINCT operands too, proving the word fix is not coincidental.
p("av_vmrghw", merge2(140), "vmrghw v2,v1,v3 -> high-word merge [A0,B0,A1,B1]")
p("av_vmrglw", merge2(396), "vmrglw v2,v1,v3 -> low-word merge [A2,B2,A3,B3]")
p("av_vpkuhum",merge2(14),  "vpkuhum v2,v1,v3: halfword->byte pack (ev_mixed-normalized UZP2.16B)")
# --- saturating HALFWORD->byte packs FIXED 2026-06-07 (ppc-jit.cpp emit_vpk_h2b): REV32+REV16
# normalize -> [SU]QXTN/QXTN2 (vA low, vB high) -> REV32 back. Operands CROSS the saturation
# boundaries (negatives AND >255) so the three signednesses are DISTINCT (a non-saturating
# operand set makes SQXTUN and UQXTN identical -> false PASS, the trap the earlier attempt hit).
# big-endian halfwords: vA={0001,0100,7FFF,8000,FF00,00FF,0080,017F}, vB={1234,FFFF,0010,8001,7F00,007F,ABCD,0005}.
_PK_A=[0x00,0x01, 0x01,0x00, 0x7F,0xFF, 0x80,0x00, 0xFF,0x00, 0x00,0xFF, 0x00,0x80, 0x01,0x7F]
_PK_B=[0x12,0x34, 0xFF,0xFF, 0x00,0x10, 0x80,0x01, 0x7F,0x00, 0x00,0x7F, 0xAB,0xCD, 0x00,0x05]
def packop(xo): return load_bytes(1,_PK_A)+load_bytes(3,_PK_B)+[vx(2,1,3,xo)]+grab()
p("av_vpkshss", packop(398), "vpkshss: halfword->byte signed source, signed-saturate (SQXTN)")
p("av_vpkshus", packop(270), "vpkshus: halfword->byte signed source, unsigned-saturate (SQXTUN)")
p("av_vpkuhus", packop(142), "vpkuhus: halfword->byte unsigned source, unsigned-saturate (UQXTN)")
# --- saturating WORD->halfword packs FIXED 2026-06-07 (ppc-jit.cpp emit_vpk_w2h): NO input
# normalize (raw .4S already = correct word values; word_element identity), [SU]QXTN/QXTN2
# .4S->.4H (vA low, vB high), then halfword-output normalize REV32+REV16. Word operands cross
# the int16 saturation boundaries (negatives + >65535 + >32767) so signedness is DISTINCT.
# big-endian words: vA={00000001,00010000,00008000,80000000}, vB={FFFF0000,00007FFF,12345678,0000FFFF}.
_PKW_A=[0x00,0x00,0x00,0x01, 0x00,0x01,0x00,0x00, 0x00,0x00,0x80,0x00, 0x80,0x00,0x00,0x00]
_PKW_B=[0xFF,0xFF,0x00,0x00, 0x00,0x00,0x7F,0xFF, 0x12,0x34,0x56,0x78, 0x00,0x00,0xFF,0xFF]
def packwop(xo): return load_bytes(1,_PKW_A)+load_bytes(3,_PKW_B)+[vx(2,1,3,xo)]+grab()
p("av_vpkswss", packwop(462), "vpkswss: word->halfword signed source, signed-saturate (SQXTN.4H)")
p("av_vpkswus", packwop(334), "vpkswus: word->halfword signed source, unsigned-saturate (SQXTUN.4H)")
p("av_vpkuwus", packwop(206), "vpkuwus: word->halfword unsigned source, unsigned-saturate (UQXTN.4H)")
# vpkuwum: word->halfword MODULO (truncate low 16 bits, no saturation) — XTN.4H/XTN2.8H via
# emit_vpk_w2h. Operands have NONZERO high halfwords + distinct low halfwords, so a saturate/
# ignore-vA/lane bug diverges. vA={1111AAAA,2222BBBB,3333CCCC,4444DDDD}, vB={5555EEEE,66660001,77770002,88880003}.
_PKM_A=[0x11,0x11,0xAA,0xAA, 0x22,0x22,0xBB,0xBB, 0x33,0x33,0xCC,0xCC, 0x44,0x44,0xDD,0xDD]
_PKM_B=[0x55,0x55,0xEE,0xEE, 0x66,0x66,0x00,0x01, 0x77,0x77,0x00,0x02, 0x88,0x88,0x00,0x03]
p("av_vpkuwum", load_bytes(1,_PKM_A)+load_bytes(3,_PKM_B)+[vx(2,1,3,78)]+grab(), "vpkuwum: word->halfword modulo (low 16 bits, XTN)")
# vpkpx FIXED 2026-06-07 (ppc-jit.cpp emit_vpkpx): pack 4+4 words -> 8 1-5-5-5 pixels via per-word
# USHR+AND bit-field extract ((a>>9)&0xfc00 | (a>>6)&0x3e0 | (a>>3)&0x1f) then word->halfword pack tail.
# Distinct words exercising all 3 fields + the high bits that DON'T appear in the pixel (so a missing
# mask diverges). Words built one-per-stw via a 4-word lvx load.
def _lw4(vT, words):
    out=[]
    for k,w in enumerate(words): out+=[lis(3,(w>>16)&0xFFFF), ori(3,w&0xFFFF), stw(3,OFF+k*4,1)]
    return out+[li(3,OFF), lvx(vT,1,3)]
p("av_vpkpx", _lw4(1,[0xFFAABBCC,0x12345678,0x80FF00FF,0x00010203])+_lw4(3,[0xDEADBEEF,0xCAFEBABE,0x7FFFFFFF,0x01020304])+[vx(2,1,3,782)]+grab4(), "vpkpx: pack 4+4 words -> 8 fully observed 1-5-5-5 pixels")
# vupkhpx/vupklpx FIXED 2026-06-07 (ppc-jit.cpp emit_vupkpx): expand 4 1-5-5-5 pixel halfwords
# (high/low half of vB) -> 4 words: sign-bit->0xff000000 alpha + 5-5-5 field expand. 8 distinct
# pixels mixing sign-bit set/clear so the alpha synthesis + half-select are non-vacuous. vupkhpx
# takes halfwords 0-3, vupklpx takes 4-7 (so the two ops give different results). vD=v2, vB=v3.
def _lh8(vT, hws):
    out=[]
    for k in range(0,8,2): out+=[lis(3,hws[k]&0xFFFF), ori(3,hws[k+1]&0xFFFF), stw(3,OFF+k*2,1)]
    return out+[li(3,OFF), lvx(vT,1,3)]
_PX8=[0x8421,0x7FFF,0x0000,0xFFFF, 0x83E0,0x041F,0xFC00,0x1234]
p("av_vupkhpx", _lh8(3,_PX8)+[vx(2,0,3,846)]+grab4(), "vupkhpx: unpack high 4 pixels -> 4 observed words (sign-bit alpha + 5-5-5)")
p("av_vupklpx", _lh8(3,_PX8)+[vx(2,0,3,974)]+grab4(), "vupklpx: unpack low 4 pixels -> 4 observed words")
# --- variable byte shifts: FIXED 2026-06-06 (ppc-jit.cpp case 260/516/772). Were
# emitting unmasked, signed, rounding NEON shifts; vsrb shifted the wrong direction.
# data=0x80..0x8F (high bit -> logical vs arith fill), amounts=0x00..0x0F (>=8 -> mask mod 8). ---
p("av_vslb",  shift2(260, 0x80, 0x00), "vslb v2,v1,v3: byte shift-left, amount masked mod 8")
p("av_vsrb",  shift2(516, 0x80, 0x00), "vsrb v2,v1,v3: byte LOGICAL shift-right (zero-fill), mask mod 8")
p("av_vsrab", shift2(772, 0x80, 0x00), "vsrab v2,v1,v3: byte ARITHMETIC shift-right (sign-fill), mask mod 8")
# Halfword/word shifts: FIXED 2026-06-06 (same fix, .8H/.4S element sizes; validated against
# byte-ASYMMETRIC lvx operands, so the ev_mixed byte order is covered). abase chosen so each
# element's amount EXCEEDS its width (halfword: 0x10 base -> low bytes >=16; word: 0x20 -> >=32),
# exercising the mod-width mask. Strong + non-vacuous (distinct high-bit lanes).
p("av_vslh",  shift2(324, 0x80, 0x10), "vslh: halfword shift-left, amount masked mod 16")
p("av_vsrh",  shift2(580, 0x80, 0x10), "vsrh: halfword LOGICAL shift-right (zero-fill), mask mod 16")
p("av_vsrah", shift2(836, 0x80, 0x10), "vsrah: halfword ARITHMETIC shift-right (sign-fill), mask mod 16")
p("av_vslw",  shift2(388, 0x80, 0x20), "vslw: word shift-left, amount masked mod 32")
p("av_vsrw",  shift2(644, 0x80, 0x20), "vsrw: word LOGICAL shift-right (zero-fill), mask mod 32")
p("av_vsraw", shift2(900, 0x80, 0x20), "vsraw: word ARITHMETIC shift-right (sign-fill), mask mod 32")
# Rotates: FIXED 2026-06-06 — NEON has no vector rotate, synthesized as
# (x<<k)|(x>>>(w-k)), k=amt&(w-1). data=0x80.. so wrapped bits are observable (a plain
# shift would drop them); amounts exercise the mod-width mask. Validated byte-asymmetric.
p("av_vrlb",  shift2(4,   0x80, 0x00), "vrlb: rotate-left byte (mod 8), wrap-around")
p("av_vrlh",  shift2(68,  0x80, 0x10), "vrlh: rotate-left halfword (mod 16), wrap-around")
p("av_vrlw",  shift2(132, 0x80, 0x20), "vrlw: rotate-left word (mod 32), wrap-around")
# --- WHOLE-VECTOR shifts (vsl bit-shift, vslo/vsro octet-shift). Authoritative XOs:
# vsl=452 vsr=708 vslo=1036 vsro=1100 (ppc-decode.cpp). The JIT had these SCRAMBLED:
# case 452 (really vsl) ran vsldoi EXT code; 1036 (vslo) ran per-byte SSHL; 1100 (vsro) ran
# per-byte NEG+USHL; vsr/vsldoi fell back to interp (correct); 1356/1420 were dead. These
# operate on the FULL 128-bit register, NOT per-lane, so the per-lane NEON ops were wrong.
# Operands: vA=v1 distinct bytes 0x10..0x1F; vB=v3 carries the shift count.
def shiftwv(xo, vb): return load_pattern(1,0x10)+load_bytes(3,vb)+[vx(2,1,3,xo)]+grab()
# vslo/vsro shift count = vB bits 121-124 (octet count); byte15=sh<<3. sh=4 -> 0x20 (set all bytes).
p("av_vslo", shiftwv(1036, [0x20]*16), "vslo: shift whole vector LEFT 4 octets, zero-fill")
p("av_vsro", shiftwv(1100, [0x20]*16), "vsro: shift whole vector RIGHT 4 octets, zero-fill")
# vsl/vsr shift count = vB bits 125-127 (bit count 0-7); all bytes' low 3 bits must match. sh=3.
p("av_vsl",  shiftwv(452,  [0x03]*16), "vsl: shift whole vector LEFT 3 bits, cross-byte carry")
p("av_vsr",  shiftwv(708,  [0x03]*16), "vsr: shift whole vector RIGHT 3 bits, cross-byte carry")
# --- FP round-to-integer (vrfin/vrfiz/vrfip/vrfim) + FP compares (vcmpgefp/vcmpgtfp).
# XOs were SCRAMBLED (label != XO); authoritative: vrfin=522 vrfiz=586 vrfip=650 vrfim=714,
# vcmpgefp=454 vcmpgtfp=710. Single-precision float lanes.  vrfin also has an
# independent ISA oracle in run.sh because interpreter/JIT parity once agreed
# on the wrong halfway-away result (#1565).
def _lw4f(vT, words):  # load 4 float-bit words into vT (reuses the word-loader shape)
    out=[]
    for k,w in enumerate(words): out+=[lis(3,(w>>16)&0xFFFF), ori(3,w&0xFFFF), stw(3,OFF+k*4,1)]
    return out+[li(3,OFF), lvx(vT,1,3)]
def vrfop(xo, words): return _lw4f(1,words)+[vx(2,0,1,xo)]+grab()  # vrfin vD,vB (vA field=0)
_RND=[0x40200000, 0xC0200000, 0x40600000, 0xC0600000]  # 2.5, -2.5, 3.5, -3.5 (distinguishes all 4 modes)
p("av_vrfin", _lw4f(1,_RND)+[vx(2,0,1,522)]+grab4(), "vrfin: ties-to-even -> 2,-2,4,-4 (independently scored)")
p("av_vrfin_halfzero", _lw4f(1,[0x3F000000,0xBF000000,0x3FC00000,0xBFC00000])+[vx(2,0,1,522)]+grab4(), "vrfin: +/-.5 retain zero sign; +/-1.5 -> +/-2")
p("av_vrfin_nj_off", set_vscr(0)+_lw4f(1,_RND)+[vx(2,0,1,522)]+grab4(), "vrfin: ties-to-even with VSCR[NJ]=0")
p("av_vrfin_nj_on", set_vscr(0x00010000)+_lw4f(1,_RND)+[vx(2,0,1,522)]+grab4(), "vrfin: identical ties-to-even with VSCR[NJ]=1")
p("av_vrfin_special", _lw4f(1,[0x00000000,0x80000000,0x7F800000,0xFF800000])+[vx(2,0,1,522)]+grab4(), "vrfin: preserve +0,-0,+inf,-inf (independently scored)")
p("av_vrfiz", vrfop(586,_RND), "vrfiz: round toward zero -> 2,-2,3,-3")
p("av_vrfip", vrfop(650,_RND), "vrfip: round toward +inf -> 3,-2,4,-3")
p("av_vrfim", vrfop(714,_RND), "vrfim: round toward -inf -> 2,-3,3,-4")
def vcmpfp(xo, wa, wb): return _lw4f(1,wa)+_lw4f(3,wb)+[vx(2,1,3,xo)]+grab()  # non-record form (no CR6)
_CA=[0x40000000, 0x40400000, 0x40000000, 0x7FC00000]  # 2.0, 3.0, 2.0, NaN
_CB=[0x40000000, 0x40000000, 0x40400000, 0x40000000]  # 2.0, 2.0, 3.0, 2.0
p("av_vcmpgefp", vcmpfp(454,_CA,_CB), "vcmpgefp: >= per lane -> [FF,FF,00,00] (eq true, NaN false)")
p("av_vcmpgtfp", vcmpfp(710,_CA,_CB), "vcmpgtfp: > per lane -> [00,FF,00,00] (eq false)")
# Saturating add/sub + signed averages: FIXED 2026-06-06. Were emitting the wrong NEON op
# (SABA/UABA abs-diff for adds, SMAXP for signed avg) and/or swapped signedness (sat-sub).
# Now SQADD/UQADD/SQSUB/UQSUB/SRHADD (capstone-verified). Boundary operands exercise the
# saturation clamp + signedness; results are lane-asymmetric (non-vacuous).
p("av_vaddubs", satop(512),  "vaddubs: unsigned saturating add, byte")
p("av_vadduhs", satop(576),  "vadduhs: unsigned saturating add, halfword")
p("av_vadduws", satop(640),  "vadduws: unsigned saturating add, word")
p("av_vaddsbs", satop(768),  "vaddsbs: signed saturating add, byte")
p("av_vaddshs", satop(832),  "vaddshs: signed saturating add, halfword")
p("av_vaddsws", satop(896),  "vaddsws: signed saturating add, word")

# VSCR[SAT] is sticky: an arithmetic result alone cannot expose a missing status
# side effect, so these vectors read VSCR through mfvscr into GPR5. The zero case
# proves a non-clamping selected operation leaves SAT clear; each clamping case
# proves its own width/signedness path sets SAT; the final case proves a later
# ordinary operation cannot clear a SAT latched by an earlier clamp. The harness pins GPR5 to the
# architectural 0/1 oracle as well as comparing interpreter and JIT REGDUMPs.
_SAT_ZERO=[0]*16
def sat_readback(xo, a, b): return set_vscr(0)+load_bytes(1,a)+load_bytes(3,b)+[vx(2,1,3,xo)]+grab_vscr()
def sat_sticky(xo, set_a=_SAT_A, set_b=_SAT_B, clear_a=_SAT_ZERO, clear_b=_SAT_B):
    return (set_vscr(0)+load_bytes(1,set_a)+load_bytes(3,set_b)+[vx(2,1,3,xo)]+
            load_bytes(1,clear_a)+load_bytes(3,clear_b)+[vx(2,1,3,xo)]+grab_vscr())
p("av_vscr_sat_vaddubs_clear", sat_readback(512,_SAT_ZERO,_SAT_B), "vaddubs: non-saturating add leaves VSCR[SAT]=0")
p("av_vscr_sat_vadduhs_clear", sat_readback(576,_SAT_ZERO,_SAT_B), "vadduhs: non-saturating add leaves VSCR[SAT]=0")
p("av_vscr_sat_vadduws_clear", sat_readback(640,_SAT_ZERO,_SAT_B), "vadduws: non-saturating add leaves VSCR[SAT]=0")
p("av_vscr_sat_vaddsbs_clear", sat_readback(768,_SAT_ZERO,_SAT_B), "vaddsbs: non-saturating add leaves VSCR[SAT]=0")
p("av_vscr_sat_vaddshs_clear", sat_readback(832,_SAT_ZERO,_SAT_B), "vaddshs: non-saturating add leaves VSCR[SAT]=0")
p("av_vscr_sat_vaddsws_clear", sat_readback(896,_SAT_ZERO,_SAT_B), "vaddsws: non-saturating add leaves VSCR[SAT]=0")
p("av_vscr_sat_vaddubs_set",   sat_readback(512,_SAT_A,_SAT_B),    "vaddubs: clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vadduhs_set",   sat_readback(576,_SAT_A,_SAT_B),    "vadduhs: clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vadduws_set",   sat_readback(640,_SAT_A,_SAT_B),    "vadduws: clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vaddsbs_set",   sat_readback(768,_SAT_A,_SAT_B),    "vaddsbs: clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vaddshs_set",   sat_readback(832,_SAT_A,_SAT_B),    "vaddshs: clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vaddsws_set",   sat_readback(896,_SAT_A,_SAT_B),    "vaddsws: clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vaddubs_sticky",sat_sticky(512),                    "vaddubs: later non-clamping add preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vadduhs_sticky",sat_sticky(576),                    "vadduhs: later non-clamping add preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vadduws_sticky",sat_sticky(640),                    "vadduws: later non-clamping add preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vaddsbs_sticky",sat_sticky(768),                    "vaddsbs: later non-clamping add preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vaddshs_sticky",sat_sticky(832),                    "vaddshs: later non-clamping add preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vaddsws_sticky",sat_sticky(896),                    "vaddsws: later non-clamping add preserves sticky VSCR[SAT]=1")
# Subtract uses a distinct clear pair. Zero minus _SAT_B would underflow in the
# unsigned forms, so it cannot serve as a clear control. _SAT_A/_SAT_B has a
# clamp at each selected width/signedness; _SUB_CLEAR_A/_SUB_CLEAR_B is safely
# in-range as byte, halfword, and word operands.
_SUB_CLEAR_A=[0x40]*16
_SUB_CLEAR_B=[0x01]*16
def sub_jit_entry():
    # mtvscr is correctly interpreter-routed. Branch over a padding word so the
    # following subtract starts a distinct JIT block, rather than borrowing the
    # fallback's interpreter execution.
    return set_vscr(0)+[branch_rel(8), 0x60000000]
def sub_sat_readback(xo, a, b): return sub_jit_entry()+load_bytes(1,a)+load_bytes(3,b)+[vx(2,1,3,xo)]+grab_vscr()
def sub_sat_sticky(xo): return (sub_jit_entry()+load_bytes(1,_SAT_A)+load_bytes(3,_SAT_B)+[vx(2,1,3,xo)]+
                               load_bytes(1,_SUB_CLEAR_A)+load_bytes(3,_SUB_CLEAR_B)+[vx(2,1,3,xo)]+grab_vscr())
p("av_vscr_sat_vsububs_clear", sub_sat_readback(1536,_SUB_CLEAR_A,_SUB_CLEAR_B), "vsububs: non-saturating subtract leaves initial VSCR[SAT]=0")
p("av_vscr_sat_vsubuhs_clear", sub_sat_readback(1600,_SUB_CLEAR_A,_SUB_CLEAR_B), "vsubuhs: non-saturating subtract leaves initial VSCR[SAT]=0")
p("av_vscr_sat_vsubuws_clear", sub_sat_readback(1664,_SUB_CLEAR_A,_SUB_CLEAR_B), "vsubuws: non-saturating subtract leaves initial VSCR[SAT]=0")
p("av_vscr_sat_vsubsbs_clear", sub_sat_readback(1792,_SUB_CLEAR_A,_SUB_CLEAR_B), "vsubsbs: non-saturating subtract leaves initial VSCR[SAT]=0")
p("av_vscr_sat_vsubshs_clear", sub_sat_readback(1856,_SUB_CLEAR_A,_SUB_CLEAR_B), "vsubshs: non-saturating subtract leaves initial VSCR[SAT]=0")
p("av_vscr_sat_vsubsws_clear", sub_sat_readback(1920,_SUB_CLEAR_A,_SUB_CLEAR_B), "vsubsws: non-saturating subtract leaves initial VSCR[SAT]=0")
p("av_vscr_sat_vsububs_set",   sub_sat_readback(1536,_SAT_A,_SAT_B), "vsububs: underflow sets VSCR[SAT]=1")
p("av_vscr_sat_vsubuhs_set",   sub_sat_readback(1600,_SAT_A,_SAT_B), "vsubuhs: underflow sets VSCR[SAT]=1")
p("av_vscr_sat_vsubuws_set",   sub_sat_readback(1664,_SAT_A,_SAT_B), "vsubuws: underflow sets VSCR[SAT]=1")
p("av_vscr_sat_vsubsbs_set",   sub_sat_readback(1792,_SAT_A,_SAT_B), "vsubsbs: signed clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vsubshs_set",   sub_sat_readback(1856,_SAT_A,_SAT_B), "vsubshs: signed clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vsubsws_set",   sub_sat_readback(1920,_SAT_A,_SAT_B), "vsubsws: signed clamp sets VSCR[SAT]=1")
p("av_vscr_sat_vsububs_sticky",sub_sat_sticky(1536), "vsububs: later non-clamping subtract preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vsubuhs_sticky",sub_sat_sticky(1600), "vsubuhs: later non-clamping subtract preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vsubuws_sticky",sub_sat_sticky(1664), "vsubuws: later non-clamping subtract preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vsubsbs_sticky",sub_sat_sticky(1792), "vsubsbs: later non-clamping subtract preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vsubshs_sticky",sub_sat_sticky(1856), "vsubshs: later non-clamping subtract preserves sticky VSCR[SAT]=1")
p("av_vscr_sat_vsubsws_sticky",sub_sat_sticky(1920), "vsubsws: later non-clamping subtract preserves sticky VSCR[SAT]=1")

# Pack narrowing has the same architectural SAT side effect as add/sub, but its
# native operation is a two-source narrow. Enter it after mtvscr's interpreter
# fallback so the selected pack begins a distinct JIT block. The existing _PK*
# inputs cross the relevant narrowing bounds; the separate 1/2 inputs are safe
# at every signedness/width and make the clear and sticky controls non-vacuous.
_PK_CLEAR_H_A=[0x00,0x01]*8
_PK_CLEAR_H_B=[0x00,0x02]*8
_PK_CLEAR_W_A=[0x00,0x00,0x00,0x01]*4
_PK_CLEAR_W_B=[0x00,0x00,0x00,0x02]*4
def pack_jit_entry():
    return set_vscr(0)+[branch_rel(8), 0x60000000]
def pack_sat_readback(xo, a, b): return pack_jit_entry()+load_bytes(1,a)+load_bytes(3,b)+[vx(2,1,3,xo)]+grab_vscr()
def pack_sat_sticky(xo, set_a, set_b, clear_a, clear_b):
    return (pack_jit_entry()+load_bytes(1,set_a)+load_bytes(3,set_b)+[vx(2,1,3,xo)]+
            load_bytes(1,clear_a)+load_bytes(3,clear_b)+[vx(2,1,3,xo)]+grab_vscr())
for _name, _xo in (("vpkshss",398),("vpkshus",270),("vpkuhus",142)):
    p("av_vscr_sat_"+_name+"_clear", pack_sat_readback(_xo,_PK_CLEAR_H_A,_PK_CLEAR_H_B), _name+": in-range halfword pack leaves VSCR[SAT]=0")
    p("av_vscr_sat_"+_name+"_set", pack_sat_readback(_xo,_PK_A,_PK_B), _name+": narrowing clamp sets VSCR[SAT]=1")
    p("av_vscr_sat_"+_name+"_sticky", pack_sat_sticky(_xo,_PK_A,_PK_B,_PK_CLEAR_H_A,_PK_CLEAR_H_B), _name+": later in-range pack preserves sticky VSCR[SAT]=1")
for _name, _xo in (("vpkswss",462),("vpkswus",334),("vpkuwus",206)):
    p("av_vscr_sat_"+_name+"_clear", pack_sat_readback(_xo,_PK_CLEAR_W_A,_PK_CLEAR_W_B), _name+": in-range word pack leaves VSCR[SAT]=0")
    p("av_vscr_sat_"+_name+"_set", pack_sat_readback(_xo,_PKW_A,_PKW_B), _name+": narrowing clamp sets VSCR[SAT]=1")
    p("av_vscr_sat_"+_name+"_sticky", pack_sat_sticky(_xo,_PKW_A,_PKW_B,_PK_CLEAR_W_A,_PK_CLEAR_W_B), _name+": later in-range pack preserves sticky VSCR[SAT]=1")
p("av_vsububs", satop(1536), "vsububs: unsigned saturating sub, byte")
p("av_vsubuhs", satop(1600), "vsubuhs: unsigned saturating sub, halfword")
p("av_vsubuws", satop(1664), "vsubuws: unsigned saturating sub, word (newly JIT-accelerated)")
p("av_vsubsbs", satop(1792), "vsubsbs: signed saturating sub, byte")
p("av_vsubshs", satop(1856), "vsubshs: signed saturating sub, halfword")
p("av_vsubsws", satop(1920), "vsubsws: signed saturating sub, word")
p("av_vavgsb",  satop(1282), "vavgsb: signed rounding average, byte")
p("av_vavgsh",  satop(1346), "vavgsh: signed rounding average, halfword")
p("av_vavgsw",  satop(1410), "vavgsw: signed rounding average, word")

# --- sum-across (horizontal reduce + SIGNED/UNSIGNED saturate). XOs: vsum4ubs=1544,
# vsum4sbs=1800, vsum4shs=1608, vsum2sws=1672, vsumsws=1928 (ppc-jit.cpp). The interp
# (execute_vector_sum) accumulates in int64 (v4si_sat_operand sat_type=int64) and clamps
# — true ground truth. Operands below drive each lane's sum PAST the int32/uint32 boundary
# so a JIT that reduces/adds vB with a PLAIN (wrapping) add diverges from the clamp.
# vA=v1, vB=v3, vD=v2 (grab stores the full v2). Lanes carry distinct values so a lane/
# element-placement bug is also non-vacuous.
def sumop(xo, A, B): return load_bytes(1,A)+load_bytes(3,B)+[vx(2,1,3,xo)]+grab4()
# Authoritative XOs (ppc-decode.cpp): vsum4ubs=1544 vsum4sbs=1800 vsum4shs=1608 vsum2sws=1672
# vsumsws=1928. (The JIT had these SCRAMBLED until 2026-06-07 — these vectors caught it.)
_VS4UBS_A=[0xFF]*16                                                                  # each word: 4*0xFF = 1020
_VS4UBS_B=[0xFF,0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0x00, 0x00,0x00,0x10,0x00, 0x00,0x00,0x00,0x00]
p("av_vsum4ubs", sumop(1544,_VS4UBS_A,_VS4UBS_B), "vsum4ubs: 4 ubytes + vB word, UNSIGNED-saturate to 0xFFFFFFFF (w0/w1 overflow)")
_VS4SBS_A=[0x7F,0x7F,0x7F,0x7F, 0x80,0x80,0x80,0x80, 0x01,0x01,0x01,0x01, 0x00,0x00,0x00,0x00]
_VS4SBS_B=[0x7F,0xFF,0xFF,0xFF, 0x80,0x00,0x00,0x00, 0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00]
p("av_vsum4sbs", sumop(1800,_VS4SBS_A,_VS4SBS_B), "vsum4sbs: 4 sbytes + vB word, SIGNED-saturate (w0->+INT_MAX, w1->-INT_MIN)")
_VS4SHS_A=[0x7F,0xFF,0x7F,0xFF, 0x80,0x00,0x80,0x00, 0x00,0x10,0x00,0x20, 0x00,0x00,0x00,0x00]
_VS4SHS_B=[0x7F,0xFF,0xFF,0xFF, 0x80,0x00,0x00,0x00, 0x00,0x00,0x00,0x10, 0x00,0x00,0x00,0x00]
p("av_vsum4shs", sumop(1608,_VS4SHS_A,_VS4SHS_B), "vsum4shs: 2 shorts + vB word, SIGNED-saturate (w0->+INT_MAX, w1->-INT_MIN)")
_VS2SWS_A=[0x50,0x00,0x00,0x00, 0x50,0x00,0x00,0x00, 0x50,0x00,0x00,0x00, 0x50,0x00,0x00,0x00]
_VS2SWS_B=[0xAA,0xAA,0xAA,0xAA, 0x10,0x00,0x00,0x00, 0xBB,0xBB,0xBB,0xBB, 0x10,0x00,0x00,0x00]
p("av_vsum2sws", sumop(1672,_VS2SWS_A,_VS2SWS_B), "vsum2sws: 2 words + vB odd word, SIGNED-saturate (both halves overflow +INT_MAX)")
_VSUMSWS_A=[0x40,0x00,0x00,0x00, 0x40,0x00,0x00,0x00, 0x40,0x00,0x00,0x00, 0x00,0x00,0x00,0x00]
_VSUMSWS_B=[0x11,0x11,0x11,0x11, 0x22,0x22,0x22,0x22, 0x33,0x33,0x33,0x33, 0x40,0x00,0x00,0x00]
p("av_vsumsws", sumop(1928,_VSUMSWS_A,_VSUMSWS_B), "vsumsws: all 4 words + vB.w3, SIGNED-saturate to +INT_MAX (sum=0x100000000)")
# Negative-direction saturation for the two WIDE ops: their clamp is SQXTN.2S (64->32 narrow),
# a DIFFERENT mechanism than the per-word SQADD — the +INT_MAX vectors above only exercise the
# positive side, so these add the negative clamp (sum < INT_MIN -> 0x80000000).
_VSUMSWS_N_A=[0xC0,0x00,0x00,0x00, 0xC0,0x00,0x00,0x00, 0xC0,0x00,0x00,0x00, 0x00,0x00,0x00,0x00]  # 3 words = -2^30
_VSUMSWS_N_B=[0x11,0x11,0x11,0x11, 0x22,0x22,0x22,0x22, 0x33,0x33,0x33,0x33, 0xC0,0x00,0x00,0x00]  # vB.w3 = -2^30
p("av_vsumsws_neg", sumop(1928,_VSUMSWS_N_A,_VSUMSWS_N_B), "vsumsws: sum=-0x100000000 -> -INT_MIN 0x80000000 (SQXTN negative clamp)")
_VS2SWS_N_A=[0xC0,0x00,0x00,0x00]*4
_VS2SWS_N_B=[0xAA,0xAA,0xAA,0xAA, 0xC0,0x00,0x00,0x00, 0xBB,0xBB,0xBB,0xBB, 0xC0,0x00,0x00,0x00]
p("av_vsum2sws_neg", sumop(1672,_VS2SWS_N_A,_VS2SWS_N_B), "vsum2sws: both halves underflow -> 0x80000000 (SQXTN negative clamp)")

# Sum-across has five different horizontal shapes, but every architectural
# clamp must publish the same sticky VSCR[SAT]. Enter after mtvscr's fallback
# so the selected sum begins a distinct JIT block. Byte value one in every
# source lane is in-range for all five reductions and exercises the reduction
# rather than using a zero-only clear control.
_SUM_CLEAR_A=[0x01]*16
_SUM_CLEAR_B=[0x01]*16
def sum_jit_entry():
    return set_vscr(0)+[branch_rel(8), 0x60000000]
def sum_sat_readback(xo, a, b): return sum_jit_entry()+load_bytes(1,a)+load_bytes(3,b)+[vx(2,1,3,xo)]+grab_vscr()
def sum_sat_sticky(xo, set_a, set_b):
    return (sum_jit_entry()+load_bytes(1,set_a)+load_bytes(3,set_b)+[vx(2,1,3,xo)]+
            load_bytes(1,_SUM_CLEAR_A)+load_bytes(3,_SUM_CLEAR_B)+[vx(2,1,3,xo)]+grab_vscr())
for _name, _xo, _a, _b in (("vsum4ubs",1544,_VS4UBS_A,_VS4UBS_B),
                             ("vsum4sbs",1800,_VS4SBS_A,_VS4SBS_B),
                             ("vsum4shs",1608,_VS4SHS_A,_VS4SHS_B),
                             ("vsum2sws",1672,_VS2SWS_A,_VS2SWS_B),
                             ("vsumsws",1928,_VSUMSWS_A,_VSUMSWS_B)):
    p("av_vscr_sat_"+_name+"_clear", sum_sat_readback(_xo,_SUM_CLEAR_A,_SUM_CLEAR_B), _name+": in-range horizontal sum leaves VSCR[SAT]=0")
    p("av_vscr_sat_"+_name+"_set", sum_sat_readback(_xo,_a,_b), _name+": horizontal clamp sets VSCR[SAT]=1")
    p("av_vscr_sat_"+_name+"_sticky", sum_sat_sticky(_xo,_a,_b), _name+": later in-range sum preserves sticky VSCR[SAT]=1")

# --- #1260 VSCR[NJ] primary-ISA baseline (test-only; intentionally red under JIT) ---
# ALTIVECPEM Rev. 3 §3.2.1.2 and vaddfp/vmaddfp descriptions: NJ=1 flushes
# denormal source operands and denormal results to same-sign zero. The literal
# expectations are ISA-derived, not copied from the local interpreter.  Keep the
# positive and negative cases separate because +0 + -0 rounds to +0; the
# negative source/result cases therefore use a sign-matched -0 addend.
_NJ_POS_SUB=[0x00,0x00,0x00,0x01]*4
_NJ_NEG_SUB=[0x80,0x00,0x00,0x01]*4
_NJ_POS_ZERO=[0x00,0x00,0x00,0x00]*4
_NJ_NEG_ZERO=[0x80,0x00,0x00,0x00]*4
_NJ_POS_NORMAL=[0x00,0x80,0x00,0x00]*4
_NJ_NEG_NORMAL=[0x80,0x80,0x00,0x00]*4
_NJ_POS_NORMAL_PLUS_SUB=[0x00,0x80,0x00,0x01]*4
_NJ_NEG_NORMAL_PLUS_SUB=[0x80,0x80,0x00,0x01]*4
_NJ_HALF=[0x3F,0x00,0x00,0x00]*4
_NJ_ONE=[0x3F,0x80,0x00,0x00]*4
_NJ_SCALE=[0x7F,0x00,0x00,0x00]*4 # 2^127: min-subnormal scales to normal 2^-22
_NJ_WORD_A=[0x12,0x34,0x56,0x78]*4
_NJ_WORD_B=[0x00,0x00,0x00,0x01]*4
def nj_jit_entry(nj):
    # mtvscr is interpreter-routed. Branch over padding so the tested FP opcode
    # begins in its own JIT block instead of inheriting the fallback execution.
    return set_vscr(nj)+[branch_rel(8), 0x60000000]
def nj_vadd(a,b,nj):
    return nj_jit_entry(nj)+load_bytes(1,a)+load_bytes(3,b)+[vx(2,1,3,10)]+grab_vscr_and_result()
def nj_vsub(a,b,nj):
    return nj_jit_entry(nj)+load_bytes(1,a)+load_bytes(3,b)+[vx(2,1,3,74)]+grab_vscr_and_result()
def nj_vmadd(a,b,c,nj):
    # va() takes bit-field order vA, vB (addend), vC (multiplier): a*c+b.
    return nj_jit_entry(nj)+load_bytes(1,a)+load_bytes(3,b)+load_bytes(4,c)+[va(2,1,3,4,46)]+grab_vscr_and_result()
def nj_vnmsub(a,b,c,nj):
    # VA-form order is vA, vB, vC; preserve vnmsubfp's -(A*C-B), not B-A*C.
    return nj_jit_entry(nj)+load_bytes(1,a)+load_bytes(3,b)+load_bytes(4,c)+[va(2,1,3,4,47)]+grab_vscr_and_result()
def nj_vadduwm(nj):
    return nj_jit_entry(nj)+load_bytes(1,_NJ_WORD_A)+load_bytes(3,_NJ_WORD_B)+[vx(2,1,3,128)]+grab_vscr_and_result()

# #1799: ALTIVECPEM Rev. 3 §3.2.1.2 flushes denormal inputs before use when
# NJ=1. vrfip §6-99 repeats that contract explicitly; vrfim §6-97 uses the
# same global mode. The four lanes expose both directional differences, signed
# zero, and unaffected ordinary values. vrfin/vrfiz are separate exceptions.
_NJ_DIRECTIONAL=[0x00,0x00,0x00,0x01, 0x80,0x00,0x00,0x01,
                 0x3F,0xA0,0x00,0x00, 0xBF,0xA0,0x00,0x00]
_NJ_SIGNED_ZERO=[0x00,0x00,0x00,0x00, 0x80,0x00,0x00,0x00,
                 0x3F,0xA0,0x00,0x00, 0xBF,0xA0,0x00,0x00]
_NJ_QNAN=[0x7F,0xC0,0x00,0x00]*4
def nj_directional_round(xo, words, nj):
    return nj_jit_entry(nj)+load_bytes(1,words)+[vx(2,0,1,xo)]+grab_vscr_and_result4()
p("av_vrfip_nj0", nj_directional_round(650,_NJ_DIRECTIONAL,0), "vrfip NJ=0: +sub -> +1, -sub -> -0")
p("av_vrfip_nj1", nj_directional_round(650,_NJ_DIRECTIONAL,0x00010000), "vrfip NJ=1: denormals flush to signed zero before ceil")
p("av_vrfim_nj0", nj_directional_round(714,_NJ_DIRECTIONAL,0), "vrfim NJ=0: +sub -> +0, -sub -> -1")
p("av_vrfim_nj1", nj_directional_round(714,_NJ_DIRECTIONAL,0x00010000), "vrfim NJ=1: denormals flush to signed zero before floor")
p("av_vrfip_signed_zero", nj_directional_round(650,_NJ_SIGNED_ZERO,0x00010000), "vrfip NJ=1 preserves signed zeros and normal ceil")
p("av_vrfim_signed_zero", nj_directional_round(714,_NJ_SIGNED_ZERO,0x00010000), "vrfim NJ=1 preserves signed zeros and normal floor")
p("av_vrfip_nan", nj_directional_round(650,_NJ_QNAN,0x00010000), "vrfip NJ=1 leaves quiet NaNs outside denormal flushing")
p("av_vrfim_nan", nj_directional_round(714,_NJ_QNAN,0x00010000), "vrfim NJ=1 leaves quiet NaNs outside denormal flushing")
p("av_vrfin_nj_directional", nj_directional_round(522,_NJ_DIRECTIONAL,0x00010000), "vrfin remains NJ-independent control")
p("av_vrfiz_nj_directional", nj_directional_round(586,_NJ_DIRECTIONAL,0x00010000), "vrfiz remains NJ-independent control")
p("av_vscr_nj_vaddfp_pos_java",    nj_vadd(_NJ_POS_SUB,_NJ_POS_ZERO,0), "NJ=0 vaddfp +min-subnormal + +0 -> +min-subnormal [ISA oracle]")
p("av_vscr_nj_vaddfp_pos_nonjava", nj_vadd(_NJ_POS_SUB,_NJ_POS_ZERO,0x00010000), "NJ=1 vaddfp flushes +min-subnormal source -> +0 [ISA oracle]")
p("av_vscr_nj_vaddfp_neg_java",    nj_vadd(_NJ_NEG_SUB,_NJ_NEG_ZERO,0), "NJ=0 vaddfp -min-subnormal + -0 -> -min-subnormal [ISA oracle]")
p("av_vscr_nj_vaddfp_neg_nonjava", nj_vadd(_NJ_NEG_SUB,_NJ_NEG_ZERO,0x00010000), "NJ=1 vaddfp flushes -min-subnormal source -> -0 [ISA oracle]")
p("av_vscr_nj_vaddfp_normal",      nj_vadd(_NJ_POS_NORMAL,_NJ_POS_ZERO,0x00010000), "NJ=1 leaves +min-normal source unchanged [negative control]")
p("av_vscr_nj_vaddfp_source_normal_java", nj_vadd(_NJ_POS_SUB,_NJ_POS_NORMAL,0), "NJ=0 vaddfp +min-subnormal + +min-normal -> 00800001 [source-flush oracle]")
p("av_vscr_nj_vaddfp_source_normal_nonjava", nj_vadd(_NJ_POS_SUB,_NJ_POS_NORMAL,0x00010000), "NJ=1 vaddfp flushes source before normal result -> 00800000 [source-flush oracle]")
p("av_vscr_nj_vaddfp_result_java", nj_vadd(_NJ_POS_NORMAL_PLUS_SUB,_NJ_NEG_NORMAL,0), "NJ=0 vaddfp normal cancellation -> +min-subnormal [result-flush oracle]")
p("av_vscr_nj_vaddfp_result_nonjava", nj_vadd(_NJ_POS_NORMAL_PLUS_SUB,_NJ_NEG_NORMAL,0x00010000), "NJ=1 vaddfp flushes normal-input denormal result -> +0 [result-flush oracle]")
# ALTIVECPEM Rev. 3 vmaxfp §6-72 and vminfp §6-81 require NJ=1 source
# truncation before the comparison.  The four lanes cover positive/negative
# subnormals, an ordinary selected operand, and the existing quiet-NaN rule.
# Min/max selects one input, so these are source-flush oracles, not a separate
# result-flush claim.  The signed-zero tie regression remains covered above.
_NJ_MINMAX_A=[0x00,0x00,0x00,0x01, 0x80,0x00,0x00,0x01,
              0x3F,0x80,0x00,0x00, 0x7F,0xC0,0x00,0x00]
_NJ_VMAX_B=[0x80,0x00,0x00,0x00, 0x80,0x80,0x00,0x00,
            0x40,0x00,0x00,0x00, 0x3F,0x80,0x00,0x00]
_NJ_VMIN_B=[0x00,0x80,0x00,0x00, 0x00,0x00,0x00,0x00,
            0x40,0x00,0x00,0x00, 0x3F,0x80,0x00,0x00]
def nj_minmax(xo, b, nj):
    return nj_jit_entry(nj)+load_bytes(1,_NJ_MINMAX_A)+load_bytes(3,b)+[vx(2,1,3,xo)]+grab_vscr_and_result4()
p("av_vscr_nj_vmaxfp_java", nj_minmax(1034,_NJ_VMAX_B,0), "NJ=0 vmaxfp retains signed subnormal sources; normal and qNaN controls [ISA oracle]")
p("av_vscr_nj_vmaxfp_nonjava", nj_minmax(1034,_NJ_VMAX_B,0x00010000), "NJ=1 vmaxfp truncates signed subnormal sources before comparison [ISA oracle]")
p("av_vscr_nj_vminfp_java", nj_minmax(1098,_NJ_VMIN_B,0), "NJ=0 vminfp retains signed subnormal sources; normal and qNaN controls [ISA oracle]")
p("av_vscr_nj_vminfp_nonjava", nj_minmax(1098,_NJ_VMIN_B,0x00010000), "NJ=1 vminfp truncates signed subnormal sources before comparison [ISA oracle]")

# ALTIVECPEM §3.2.4.1 selects NaN sources in A/B order and quiets only a
# selected SNaN.  The four lanes distinguish positive/negative SNaN payloads,
# B selection, and an earlier QNaN(A) that must win unchanged over SNaN(B).
# SAT starts set while NJ changes so the result check also catches VSCR damage.
_MINMAX_SNAN_A=[0x7F800001,0x3F800000,0x7FC12345,0xFF800155]
_MINMAX_SNAN_B=[0x40000000,0xFF800002,0x7F8002AA,0xFFC54321]
def minmax_snan(xo, nj, vd=2):
    return (nj_jit_entry(nj | 1)+_lw4f(1,_MINMAX_SNAN_A)+_lw4f(3,_MINMAX_SNAN_B)+
            [vx(vd,1,3,xo)]+[mfvscr(5),li(3,OFF+0x20),stvx(5,1,3),lwz(5,OFF+0x2C,1),
            li(3,OFF+0x30),stvx(vd,1,3),lwz(6,OFF+0x30,1),lwz(7,OFF+0x34,1),
            lwz(8,OFF+0x38,1),lwz(9,OFF+0x3c,1)])
for _name, _xo in (("vmaxfp",1034),("vminfp",1098)):
    p("av_%s_snan_nj0" % _name, minmax_snan(_xo,0), _name+": NJ=0 quiets selected signed SNaNs; QNaN(A) wins")
    p("av_%s_snan_nj1" % _name, minmax_snan(_xo,0x00010000), _name+": NJ=1 retains NaN selection/quieting and SAT")
    p("av_%s_snan_alias_va" % _name, minmax_snan(_xo,0x00010000,1), _name+": VD==VA preserves selected NaN lanes")
    p("av_%s_snan_alias_vb" % _name, minmax_snan(_xo,0x00010000,3), _name+": VD==VB preserves selected NaN lanes")
# ALTIVECPEM Rev. 3 vsubfp §6-156: NJ applies before and after subtraction.
# The normal-result source cases cannot be masked by result flushing; the normal-input
# cancellation cases cannot be satisfied by source flushing alone.
p("av_vscr_nj_vsubfp_source_pos_java", nj_vsub(_NJ_POS_SUB,_NJ_NEG_NORMAL,0), "NJ=0 vsubfp +min-subnormal - -min-normal -> 00800001 [source-flush oracle]")
p("av_vscr_nj_vsubfp_source_pos_nonjava", nj_vsub(_NJ_POS_SUB,_NJ_NEG_NORMAL,0x00010000), "NJ=1 vsubfp flushes +min-subnormal source before normal result -> 00800000 [source-flush oracle]")
p("av_vscr_nj_vsubfp_source_neg_java", nj_vsub(_NJ_NEG_SUB,_NJ_POS_NORMAL,0), "NJ=0 vsubfp -min-subnormal - +min-normal -> 80800001 [source-flush oracle]")
p("av_vscr_nj_vsubfp_source_neg_nonjava", nj_vsub(_NJ_NEG_SUB,_NJ_POS_NORMAL,0x00010000), "NJ=1 vsubfp flushes -min-subnormal source before normal result -> 80800000 [source-flush oracle]")
p("av_vscr_nj_vsubfp_result_pos_java", nj_vsub(_NJ_POS_NORMAL_PLUS_SUB,_NJ_POS_NORMAL,0), "NJ=0 vsubfp normal subtraction -> +min-subnormal [result-flush oracle]")
p("av_vscr_nj_vsubfp_result_pos_nonjava", nj_vsub(_NJ_POS_NORMAL_PLUS_SUB,_NJ_POS_NORMAL,0x00010000), "NJ=1 vsubfp flushes normal-input +min-subnormal result -> +0 [result-flush oracle]")
p("av_vscr_nj_vsubfp_result_neg_java", nj_vsub(_NJ_NEG_NORMAL_PLUS_SUB,_NJ_NEG_NORMAL,0), "NJ=0 vsubfp normal subtraction -> -min-subnormal [result-flush oracle]")
p("av_vscr_nj_vsubfp_result_neg_nonjava", nj_vsub(_NJ_NEG_NORMAL_PLUS_SUB,_NJ_NEG_NORMAL,0x00010000), "NJ=1 vsubfp flushes normal-input -min-subnormal result -> -0 [result-flush oracle]")
p("av_vscr_nj_vmaddfp_pos_java",    nj_vmadd(_NJ_POS_NORMAL,_NJ_POS_ZERO,_NJ_HALF,0), "NJ=0 vmaddfp +min-normal * 0.5 + +0 -> +subnormal [ISA oracle]")
p("av_vscr_nj_vmaddfp_pos_nonjava", nj_vmadd(_NJ_POS_NORMAL,_NJ_POS_ZERO,_NJ_HALF,0x00010000), "NJ=1 vmaddfp flushes +subnormal result -> +0 [ISA oracle]")
p("av_vscr_nj_vmaddfp_neg_java",    nj_vmadd(_NJ_NEG_NORMAL,_NJ_NEG_ZERO,_NJ_HALF,0), "NJ=0 vmaddfp -min-normal * 0.5 + -0 -> -subnormal [ISA oracle]")
p("av_vscr_nj_vmaddfp_neg_nonjava", nj_vmadd(_NJ_NEG_NORMAL,_NJ_NEG_ZERO,_NJ_HALF,0x00010000), "NJ=1 vmaddfp flushes -subnormal result -> -0 [ISA oracle]")
p("av_vscr_nj_vmaddfp_source_scale_java", nj_vmadd(_NJ_POS_SUB,_NJ_POS_ZERO,_NJ_SCALE,0), "NJ=0 vmaddfp +min-subnormal * 2^127 -> normal 2^-22 [source-flush oracle]")
p("av_vscr_nj_vmaddfp_source_scale_nonjava", nj_vmadd(_NJ_POS_SUB,_NJ_POS_ZERO,_NJ_SCALE,0x00010000), "NJ=1 vmaddfp flushes source before normal-scale product -> +0 [source-flush oracle]")
# NXP ALTIVECPIM Rev. 3 Fig. 4-85 (PDF p. 122): d=-(a*c-b); NJ applies before/after.
# NJ=1 source controls produce normal values; result controls use normal inputs and
# signed cancellation, so neither stage can be satisfied by the other.
p("av_vscr_nj_vnmsubfp_source_pos_java", nj_vnmsub(_NJ_POS_SUB,_NJ_POS_NORMAL,_NJ_ONE,0), "NJ=0 vnmsubfp -(+sub*1 - +normal) -> 007fffff [source-flush oracle]")
p("av_vscr_nj_vnmsubfp_source_pos_nonjava", nj_vnmsub(_NJ_POS_SUB,_NJ_POS_NORMAL,_NJ_ONE,0x00010000), "NJ=1 vnmsubfp flushes +sub source before normal result -> 00800000 [source-flush oracle]")
p("av_vscr_nj_vnmsubfp_source_neg_java", nj_vnmsub(_NJ_NEG_SUB,_NJ_NEG_NORMAL,_NJ_ONE,0), "NJ=0 vnmsubfp -(-sub*1 - -normal) -> 807fffff [source-flush oracle]")
p("av_vscr_nj_vnmsubfp_source_neg_nonjava", nj_vnmsub(_NJ_NEG_SUB,_NJ_NEG_NORMAL,_NJ_ONE,0x00010000), "NJ=1 vnmsubfp flushes -sub source before normal result -> 80800000 [source-flush oracle]")
p("av_vscr_nj_vnmsubfp_result_pos_java", nj_vnmsub(_NJ_POS_NORMAL,_NJ_POS_NORMAL,_NJ_HALF,0), "NJ=0 vnmsubfp -(+normal*0.5 - +normal) -> 00400000 [result-flush oracle]")
p("av_vscr_nj_vnmsubfp_result_pos_nonjava", nj_vnmsub(_NJ_POS_NORMAL,_NJ_POS_NORMAL,_NJ_HALF,0x00010000), "NJ=1 vnmsubfp flushes normal-input +sub result -> +0 [result-flush oracle]")
p("av_vscr_nj_vnmsubfp_result_neg_java", nj_vnmsub(_NJ_NEG_NORMAL,_NJ_NEG_NORMAL,_NJ_HALF,0), "NJ=0 vnmsubfp -(-normal*0.5 - -normal) -> 80400000 [result-flush oracle]")
p("av_vscr_nj_vnmsubfp_result_neg_nonjava", nj_vnmsub(_NJ_NEG_NORMAL,_NJ_NEG_NORMAL,_NJ_HALF,0x00010000), "NJ=1 vnmsubfp flushes normal-input -sub result -> -0 [result-flush oracle]")
p("av_vscr_nj_vadduwm_control", nj_vadduwm(0x00010000), "NJ=1 does not affect integer vadduwm; VSCR and result are independent [negative control]")

# ALTIVECPEM Rev. 3 §3.2.1.2, vexptefp (PDF p. 179) and vlogefp
# (PDF p. 181): NJ flushes binary32 denormal operands and results.  These are
# deliberately interpreter-routed operations; the JIT's native-block witness
# proves only dispatch around the fallback, never native exp/log execution.
#
# exp2(-min-subnormal) is intentionally absent as an input-flush claim: it
# rounds to 1.0 either way.  exp2(-149) instead makes result flushing visible.
# vlogefp +/-min-subnormal distinguish input flushing.  The normal/qNaN/Inf/
# signed-zero lanes are controls, not a broad estimate-accuracy assertion.
_EXPLOG_SPECIAL=[0x3F800000,0x7FC00000,0x7F800000,0xFF800000]
_EXPLOG_LOG_TINY=[0x00000001,0x80000001,0x00000000,0x80000000]
_EXPLOG_EXP_TINY=[0xC3150000,0x80000001,0x00000000,0x7F800000]
def nj_explog(xo, words, nj):
    return nj_jit_entry(nj)+_lw4f(3,words)+[vx(2,0,3,xo)]+grab_vscr_and_result4()
def nj_explog_alias(xo, words, nj):
    # vD==vB: retain each source lane before overwriting the same destination lane.
    return nj_jit_entry(nj)+_lw4f(2,words)+[vx(2,0,2,xo)]+grab_vscr_and_result4()
p("av_vscr_nj_vexptefp_special_nj0", nj_explog(394,_EXPLOG_SPECIAL,0),
  "NJ=0 vexptefp controls: 1,qNaN,+inf,-inf -> 2,qNaN,+inf,+0 [literal control]")
p("av_vscr_nj_vexptefp_special_nj1", nj_explog(394,_EXPLOG_SPECIAL,0x00010000),
  "NJ=1 vexptefp preserves normal/qNaN/infinity controls [literal control]")
p("av_vscr_nj_vexptefp_flush_nj0", nj_explog(394,_EXPLOG_EXP_TINY,0),
  "NJ=0 vexptefp: -149 result is +min-subnormal; other lanes are controls")
p("av_vscr_nj_vexptefp_flush_nj1", nj_explog(394,_EXPLOG_EXP_TINY,0x00010000),
  "NJ=1 vexptefp flushes exp2(-149) result to +0; -min-subnormal is non-discriminating")
p("av_vscr_nj_vexptefp_alias_nj0", nj_explog_alias(394,_EXPLOG_EXP_TINY,0),
  "NJ=0 vexptefp vD==vB: all lanes retain their source before result overwrite [alias control]")
p("av_vscr_nj_vexptefp_alias_nj1", nj_explog_alias(394,_EXPLOG_EXP_TINY,0x00010000),
  "NJ=1 vexptefp vD==vB: all lanes retain their source before result overwrite [alias control]")
p("av_vscr_nj_vlogefp_special_nj0", nj_explog(458,_EXPLOG_SPECIAL,0),
  "NJ=0 vlogefp controls: 1,qNaN,+inf,-inf -> +0,qNaN,+inf,qNaN [literal control]")
p("av_vscr_nj_vlogefp_special_nj1", nj_explog(458,_EXPLOG_SPECIAL,0x00010000),
  "NJ=1 vlogefp preserves normal/qNaN/infinity controls [literal control]")
p("av_vscr_nj_vlogefp_flush_nj0", nj_explog(458,_EXPLOG_LOG_TINY,0),
  "NJ=0 vlogefp: +min-subnormal -> about -149; -min-subnormal -> qNaN; signed zeros -> -inf")
p("av_vscr_nj_vlogefp_flush_nj1", nj_explog(458,_EXPLOG_LOG_TINY,0x00010000),
  "NJ=1 vlogefp flushes +/-min-subnormal inputs to signed zero, so all lanes -> -inf")
p("av_vscr_nj_vlogefp_alias_nj0", nj_explog_alias(458,_EXPLOG_LOG_TINY,0),
  "NJ=0 vlogefp vD==vB: all lanes retain their source before result overwrite [alias control]")
p("av_vscr_nj_vlogefp_alias_nj1", nj_explog_alias(458,_EXPLOG_LOG_TINY,0x00010000),
  "NJ=1 vlogefp vD==vB: all lanes retain their source before result overwrite [alias control]")
# NXP ALTIVECPEM Rev. 3 §3.2.1.2 requires both input and result denormal
# flushing when NJ is set.  These estimate controls retain all four result
# lanes and VSCR in GPR5.  SAT starts set so the mfvscr readback also proves
# that changing NJ did not disturb the unrelated sticky status bit.
_NJ_EST_SOURCE=[0x007FFFFF, 0x807FFFFF, 0x3F800000, 0x7FC00000]
_NJ_EST_RESULT=[0x7F000000, 0xFF000000, 0x00000000, 0x80000000]
_NJ_EST_SPECIAL=[0x00000000, 0x80000000, 0x7F800000, 0xFF800000]
def nj_estimate(xo, words, nj):
    return nj_jit_entry(nj | 1)+_lw4f(1,words)+[vx(2,0,1,xo)]+grab_vscr_and_result4()
def nj_estimate_alias(xo, words, nj):
    # vD==vB must retain every source lane until the operation has consumed it.
    # The four-lane readback catches a store that overwrites the next loop input;
    # VSCR begins with SAT set so alias coverage also preserves status state.
    return nj_jit_entry(nj | 1)+_lw4f(2,words)+[vx(2,0,2,xo)]+grab_vscr_and_result4()
for _name, _xo in (("vrefp",266),("vrsqrtefp",330)):
    p("av_vscr_nj_"+_name+"_source_java", nj_estimate(_xo,_NJ_EST_SOURCE,0), _name+": NJ=0 retains signed max-subnormal sources; normal/qNaN controls [ISA oracle]")
    p("av_vscr_nj_"+_name+"_source_nonjava", nj_estimate(_xo,_NJ_EST_SOURCE,0x00010000), _name+": NJ=1 flushes signed max-subnormal sources before estimate [ISA oracle]")
    p("av_vscr_nj_"+_name+"_special_java", nj_estimate(_xo,_NJ_EST_SPECIAL,0), _name+": NJ=0 signed-zero and infinity special-value controls [ISA oracle]")
    p("av_vscr_nj_"+_name+"_special_nonjava", nj_estimate(_xo,_NJ_EST_SPECIAL,0x00010000), _name+": NJ=1 retains signed-zero and infinity special values [ISA oracle]")
    p("av_vscr_nj_"+_name+"_alias_java", nj_estimate_alias(_xo,_NJ_EST_SOURCE,0), _name+": NJ=0 vD==vB retains all input lanes [alias control]")
    p("av_vscr_nj_"+_name+"_alias_nonjava", nj_estimate_alias(_xo,_NJ_EST_SOURCE,0x00010000), _name+": NJ=1 vD==vB flushes before each estimate lane [alias control]")
# Only reciprocal has a non-vacuous result-stage discriminator: reciprocal of
# +/-2^127 is signed subnormal in Java mode and signed zero in NJ mode.  Rsqrt
# of a normal positive binary32 input cannot generally create such a result.
p("av_vscr_nj_vrefp_result_java", nj_estimate(266,_NJ_EST_RESULT,0), "vrefp: NJ=0 preserves signed subnormal estimate results [ISA oracle]")
p("av_vscr_nj_vrefp_result_nonjava", nj_estimate(266,_NJ_EST_RESULT,0x00010000), "vrefp: NJ=1 flushes signed subnormal estimate results [ISA oracle]")

# --- vperm (VA-form XO=43): ev_mixed-aware permute (approach-B fix) -------------------
# result_byte[i] = (vA||vB)[ vC[i] & 0x1F ]   (vA||vB = 32-byte BIG-ENDIAN concatenation,
# byte0 = MSB of vA .. byte15 = LSB of vA, byte16 = MSB of vB .. byte31 = LSB of vB).
# The pre-fix JIT emitted a raw TBL on ev_mixed-loaded regs with NO REV32 normalize and NO
# index mask -> per-word byte reversal (+ zeros for indices>=32). grab4 captures all 16
# output bytes so a reversal anywhere is caught. vD=v2 (grab4 stores v2).
def vperm_test(vc_bytes, a_base=0x00, b_base=0x10):
    # vA=v1 (a_base..a_base+15), vB=v3 (b_base..+15), vC=v5 (vc_bytes), vperm v2,v1,v3,v5.
    return load_pattern(1,a_base)+load_pattern(3,b_base)+load_bytes(5,vc_bytes)+[va(2,1,3,5,43)]+grab4()

# ANCHOR (coordinator-supplied, hand==interp lane-for-lane): lvsl-realign idiom, sh=4.
#   v0=00..0F, v1=04..13, vperm v2,v0,v1,v1 -> v2 = bytes[04..0F,04,05,06,07].
#   Expected r5..r8 = {04050607, 08090A0B, 0C0D0E0F, 04050607}.
#   Pre-fix JIT gives per-word reversal {07060504,0B0A0908,0F0E0D0C,07060504}.
p("vperm_lvsl_realign",
  [li(3,0), lvsl(0,0,3), li(4,4), lvsl(1,0,4), va(2,0,1,1,43),
   li(3,0x600), stvx(2,1,3), lwz(5,0x600,1), lwz(6,0x604,1), lwz(7,0x608,1), lwz(8,0x60C,1)],
  "vperm v2,v0,v1,v1 (lvsl sh=4 realign) -> 04050607 08090A0B 0C0D0E0F 04050607 [ANCHOR]")

# (a) hand-computed non-trivial table + mixed selection (both halves, cross-word).
#   vA=0x10..0x1F, vB=0x20..0x2F; vC picks: see comment. Expected r5..r8 hand-derived below.
p("vperm_anchor",
  vperm_test([0x0F,0x0E,0x0D,0x0C, 0x13,0x17,0x1B,0x1F, 0x00,0x08,0x10,0x18, 0x03,0x1C,0x07,0x14],
             0x10, 0x20),
  "vperm mixed table/select -> 1F1E1D1C 23272B2F 10182028 132C1724 [hand==interp]")

# (b) shift-mod-4 classes of the lvsl realignment (identity table so result = index): sh=8, sh=12.
p("vperm_shift8",  vperm_test(list(range(0x08,0x18))),
  "vperm identity, indices 08..17 -> 08090A0B 0C0D0E0F 10111213 14151617")
p("vperm_shift12", vperm_test(list(range(0x0C,0x1C))),
  "vperm identity, indices 0C..1B -> 0C0D0E0F 10111213 14151617 18191A1B")

# (c) merge/reverse pattern: full byte reverse via identity table.
p("vperm_reverse", vperm_test(list(range(0x0F,-1,-1))),
  "vperm identity, reversed indices 0F..00 -> 0F0E0D0C 0B0A0908 07060504 03020100")

# (d) index bytes >= 32 (bit5/6/7 set): must be masked &0x1F (else raw NEON TBL returns 0).
#   identity table so result = vC & 0x1F. Exercises the AND-0x1F step of the fix.
p("vperm_mask",
  vperm_test([0x20,0x3F,0x80,0xA5, 0x5F,0xE3,0x1F,0x00, 0xFF,0x40,0x21,0xC2, 0x9D,0x7E,0x10,0x08]),
  "vperm masked indices -> 001F0005 1F031F00 1F000102 1D1E1008 [exercises &0x1F]")

# --- 2026-07-07 coverage-gap audit (post-vperm-fix). Each vector below was RED-first
# reasoned then confirmed against the differential harness. IMPORTANT LESSON: the JIT
# switch dispatches on the RAW 11-bit XO (op & 0x7FF); several audit "targets" turned out
# to sit at WRONG/dead XOs, so use the ARCHITECTURAL XO (ppc-decode.cpp), not a case label.
def mfcr(r): return 0x7C000026|(r<<21)
def mtcrf_all(r): return 0x7C0FF120|(r<<21)

# #1795: NXP ALTIVECPEM Rev. 3 requires VSCR[NJ] to flush denormal FP
# comparison inputs before evaluating vcmpbfp/vcmpeqfp/vcmpgefp/vcmpgtfp.
# Record all four result words (r6/r8/r9/r10) and whole CR (r7), so the literal
# result/CR6 contract cannot pass through interpreter/JIT parity alone.
def grab_fp_compare():
    return [li(3,OFF+0x20), stvx(2,1,3), lwz(6,OFF+0x20,1),
            lwz(8,OFF+0x24,1), lwz(9,OFF+0x28,1), lwz(10,OFF+0x2c,1), mfcr(7)]
def fp_compare(xo, a, b, record=False, nj=None):
    # Seed every CR field, including CR6.  Non-dot forms must preserve it;
    # dot forms may replace CR6 only.
    pre=[lis(3,0xA5A5), ori(3,0x5A5A), mtcrf_all(3)]
    if nj is not None:
        pre += set_vscr(0x00010000 if nj else 0)+[branch_rel(8), 0x60000000]
    return pre+_lw4f(1,a)+_lw4f(3,b)+[vx(2,1,3,xo+(1024 if record else 0))]+grab_fp_compare()

_POS_SUB=[0x00000001]*4
_NEG_SUB=[0x80000001]*4
_ZERO=[0]*4
_ONE=[0x3F800000]*4
# NJ0 controls and NJ1 treatments are literal NXP result oracles.  Each pair
# changes only NJ: they prove the mode has an effect on denormals while normal
# operands (below) remain ordinary comparisons.
p("av_fp_cmpbfp_nj0", fp_compare(966,_ZERO,_NEG_SUB,nj=False), "vcmpbfp NJ=0: negative subnormal bound is out of bounds -> C0000000")
p("av_fp_cmpbfp_nj1", fp_compare(966,_ZERO,_NEG_SUB,nj=True),  "vcmpbfp NJ=1: -subnormal bound flushes to -0 -> 00000000")
p("av_fp_cmpeqfp_nj0", fp_compare(198,_POS_SUB,_ZERO,nj=False), "vcmpeqfp NJ=0: +subnormal != +0 -> 00000000")
p("av_fp_cmpeqfp_nj1", fp_compare(198,_POS_SUB,_ZERO,nj=True),  "vcmpeqfp NJ=1: +subnormal flushes to +0 -> FFFFFFFF")
p("av_fp_cmpgefp_nj0", fp_compare(454,_NEG_SUB,_ZERO,nj=False), "vcmpgefp NJ=0: -subnormal >= +0 is false -> 00000000")
p("av_fp_cmpgefp_nj1", fp_compare(454,_NEG_SUB,_ZERO,nj=True),  "vcmpgefp NJ=1: -subnormal flushes to -0, -0 >= +0 -> FFFFFFFF")
p("av_fp_cmpgtfp_nj0", fp_compare(710,_POS_SUB,_ZERO,nj=False), "vcmpgtfp NJ=0: +subnormal > +0 -> FFFFFFFF")
p("av_fp_cmpgtfp_nj1", fp_compare(710,_POS_SUB,_ZERO,nj=True),  "vcmpgtfp NJ=1: +subnormal flushes to +0, +0 > +0 false")
p("av_fp_cmpeqfp_normal_nj1", fp_compare(198,_ONE,_ONE,nj=True), "vcmpeqfp NJ=1 normal control: 1.0 == 1.0 remains FFFFFFFF")
p("av_fp_cmpeqfp_nan", fp_compare(198,[0x7FC00000]*4,_ONE,nj=False), "vcmpeqfp NaN control: NaN never compares equal")

# Dot forms own CR6.  The all/mixed/zero cases below assert the complete result
# classification; vcmpbfp has no all-ones CR6 state by architecture (C1=0).
p("av_fp_cmpbfp_rec_zero", fp_compare(966,_ZERO,_ONE,record=True), "vcmpbfp. all in-bounds -> result zero, CR6=2")
p("av_fp_cmpbfp_rec_mixed", fp_compare(966,[0,0x40000000,0,0x40000000],_ONE,record=True), "vcmpbfp. mixed bounds result -> CR6=0")
for name,xo,all_a,all_b,false_a,false_b,mix_a,mix_b in [
    ("cmpeqfp",198,_ONE,_ONE,_ZERO,_ONE,[0x3F800000,0,0x3F800000,0],_ONE),
    ("cmpgefp",454,_ONE,_ZERO,_ZERO,_ONE,[0x3F800000,0,0x3F800000,0],[0,0x3F800000,0,0x3F800000]),
    ("cmpgtfp",710,_ONE,_ZERO,_ZERO,_ONE,[0x3F800000,0,0x3F800000,0],[0,0x3F800000,0,0x3F800000]),
]:
    p("av_fp_%s_rec_all" % name, fp_compare(xo,all_a,all_b,record=True), "%s. all true -> CR6=8" % name)
    p("av_fp_%s_rec_zero" % name, fp_compare(xo,false_a,false_b,record=True), "%s. all false -> CR6=2" % name)
    p("av_fp_%s_rec_mixed" % name, fp_compare(xo,mix_a,mix_b,record=True), "%s. mixed -> CR6=0" % name)
# vctsxs/vctuxs (XO 970/906): the VX UIMM (vA field) is a 2^UIMM scale the native FCVTZS/U
# ignored. FIXED -> interp. vB floats, UIMM=1. RED-before {1,2,2,-1} vs interp {2,4,5,-3}.
_F_S=[0x3F800000,0x40000000,0x40200000,0xBFC00000]  # 1.0,2.0,2.5,-1.5
_F_U=[0x3F800000,0x40000000,0x40200000,0x40900000]  # 1.0,2.0,2.5,4.5
def _lw4fv(vT, words):  # local 4-float-word loader (same shape as _lw4)
    out=[]
    for k,w in enumerate(words): out+=[lis(3,(w>>16)&0xFFFF), ori(3,w&0xFFFF), stw(3,OFF+k*4,1)]
    return out+[li(3,OFF), lvx(vT,1,3)]
p("av_vctsxs_uimm", _lw4fv(1,_F_S)+[vx(2,1,1,970)]+grab4(), "vctsxs UIMM=1 scale: interp *2 then trunc; native ignored scale (FIXED->interp)")
p("av_vctuxs_uimm", _lw4fv(1,_F_U)+[vx(2,1,1,906)]+grab4(), "vctuxs UIMM=1 scale (FIXED->interp)")
# vexptefp/vlogefp: REAL XOs are 394/458 (NOT 354/418 -- those are dead). Native emitted
# FRINTN/FRINTZ (a round), the WRONG function. FIXED -> interp (exp2f/log2f).
_F_E=[0x00000000,0x3F800000,0x40000000,0x40400000]  # 0,1,2,3 -> exp2 {1,2,4,8}
_F_L=[0x3F800000,0x40000000,0x40800000,0x41000000]  # 1,2,4,8 -> log2 {0,1,2,3}
p("av_vexptefp", _lw4fv(1,_F_E)+[vx(2,0,1,394)]+grab4(), "vexptefp 2^x (XO 394): interp {1,2,4,8}; native was FRINTN (FIXED->interp)")
p("av_vlogefp",  _lw4fv(1,_F_L)+[vx(2,0,1,458)]+grab4(), "vlogefp log2 (XO 458): interp {0,1,2,3}; native was FRINTZ (FIXED->interp)")
# #1804: NJ applies before and after these two estimates.  exp(-149) isolates
# result flushing; log(+/-subnormal) isolates input flushing.  Four lanes keep
# a shared lane bug from hiding behind a one-word witness.
def nj_explog(xo, words, nj):
    return nj_jit_entry(nj)+_lw4fv(1,words)+[vx(2,0,1,xo)]+grab_vscr_and_result4()
def grab_vscr_and_result4():
    return [mfvscr(5),li(3,OFF+0x20),stvx(5,1,3),lwz(5,OFF+0x2C,1),li(3,OFF+0x30),stvx(2,1,3),lwz(6,OFF+0x30,1),lwz(7,OFF+0x34,1),lwz(8,OFF+0x38,1),lwz(9,OFF+0x3C,1)]
_EXP_NEG149=[0xC3150000]*4
_LOG_POS_SUB=[0x00000001]*4
_LOG_NEG_SUB=[0x80000001]*4
p("av_vexptefp_nj0_result",nj_explog(394,_EXP_NEG149,0),"vexptefp NJ=0: exp2(-149) is +minsub")
p("av_vexptefp_nj1_result",nj_explog(394,_EXP_NEG149,0x10000),"vexptefp NJ=1: flushes +minsub result")
p("av_vlogefp_nj1_pos_input",nj_explog(458,_LOG_POS_SUB,0x10000),"vlogefp NJ=1: +sub input flushes to +zero")
p("av_vlogefp_nj1_neg_input",nj_explog(458,_LOG_NEG_SUB,0x10000),"vlogefp NJ=1: -sub input flushes to -zero")
# #1260 finite-domain experiment: estimate instructions are permitted an
# architectural error bound, but the current harness compares exact REGDUMPs.
_F_EST=[0x40400000,0x40A00000,0x41200000,0x3F000000] # 3,5,10,0.5
p("exp_vrefp_finite", _lw4fv(1,_F_EST)+[vx(2,0,1,266)]+grab4(), "vrefp finite non-powers: characterize exact interpreter/JIT mismatch")
p("exp_vrsqrtefp_finite", _lw4fv(1,_F_EST)+[vx(2,0,1,330)]+grab4(), "vrsqrtefp finite non-powers: exact interpreter/JIT parity")
# vcmpequw. RECORD form (Rc=1 -> vxo = 0x400|134 = 1158): native CR6
# reduction must distinguish all true (8), all false (2), and mixed (0).
p("av_vcmpequw_rec_true", [lis(3,0xA5A5), ori(3,0x5A5A), mtcrf_all(3), vspltisb(0,5), vx(2,0,0,1158), mfcr(5)], "vcmpequw. all-equal -> CR6=8, all other seeded CR fields preserved")
p("av_vcmpequw_rec_false", [vspltisb(0,5), vspltisb(1,6), vx(2,0,1,1158), mfcr(5)], "vcmpequw. all-unequal -> CR6=2")
p("av_vcmpequw_rec_mixed", _lw4(0,[5,5,5,5])+_lw4(1,[5,6,5,6])+[vx(2,0,1,1158), mfcr(5)], "vcmpequw. mixed -> CR6=0")
p("av_vcmpequb_rec", [vspltisb(0,5), vx(2,0,0,1030), mfcr(5)], "vcmpequb. remains interpreter-routed and records CR6")
# vupkhsb/hsh/lsb/lsh REAL XOs 526/590/654/718 (the native cases sit at DEAD 814/878/942/1006).
# Real ops fall through to interp -> already correct. GUARD interp==JIT (sign-extend unpack).
_UPK=[0x7F,0x80,0x01,0xFF, 0x00,0x81,0x7E,0xFE, 0x10,0x90,0x20,0xA0, 0x30,0xB0,0x40,0xC0]
p("av_vupkhsb", load_bytes(3,_UPK)+[vx(2,0,3,526)]+grab4(),  "vupkhsb (XO 526): sign-extend high 8 bytes -> 8 halfwords (interp-routed GUARD)")
p("av_vupkhsh", load_bytes(3,_UPK)+[vx(2,0,3,590)]+grab4(),  "vupkhsh (XO 590): sign-extend high 4 halfwords -> 4 words (GUARD)")
p("av_vupklsb", load_bytes(3,_UPK)+[vx(2,0,3,654)]+grab4(),  "vupklsb (XO 654): sign-extend low 8 bytes -> 8 halfwords (GUARD)")
p("av_vupklsh", load_bytes(3,_UPK)+[vx(2,0,3,718)]+grab4(),  "vupklsh (XO 718): sign-extend low 4 halfwords -> 4 words (GUARD)")
# vmulosb/vmulesb (XO 264/776): signed even/odd byte multiply via emit_vmul_byte (SMULL).
# Previously "prospective, no signed vector"; now proven GREEN with sign-crossing operands.
_MS_A=[0x7F,0x80,0x01,0xFF, 0x40,0xC0,0x10,0x90, 0x7E,0x81,0x02,0xFE, 0x41,0xC1,0x11,0x91]
_MS_B=[0x02,0x7F,0xFE,0x03, 0xC1,0x41,0x91,0x11, 0x03,0x80,0xFF,0x02, 0xC0,0x40,0x90,0x10]
p("av_vmulosb", load_bytes(1,_MS_A)+load_bytes(3,_MS_B)+[vx(2,1,3,264)]+grab4(), "vmulosb signed odd byte mul (SMULL): confirms emit_vmul_byte signed path")
p("av_vmulesb", load_bytes(1,_MS_A)+load_bytes(3,_MS_B)+[vx(2,1,3,776)]+grab4(), "vmulesb signed even byte mul (SMULL)")

# Saturating-pack source/destination overlap is architectural, including the
# interpreter fallback shared by both harness lanes. Differential equality alone
# missed unread VB being overwritten. Observe VSCR AND every output byte, then
# pin both lanes to the independent scalar ISA clamp oracle emitted below.
_PACK_ALIAS_FORMS=(
    ("vpkshss",398,16,True,True), ("vpkshus",270,16,True,False),
    ("vpkuhus",142,16,False,False), ("vpkswss",462,32,True,True),
    ("vpkswus",334,32,True,False), ("vpkuwus",206,32,False,False))
# All five equality partitions; never seed a shared VA/VB twice with different
# values. For a_b/all, the architectural pair is A,A, not an impossible A,B.
_PACK_ALIAS_REGS=(("distinct",2,1,3),("d_a",1,1,3),("d_b",3,1,3),
                  ("a_b",2,1,1),("all",1,1,1))
_PACK_ALIAS_CLAMP={16:([-32768,-129,-128,-1,0,127,128,256],
                       [32767,-32767,1,2,254,255,-2,129]),
                   32:([-2147483648,-32769,-32768,-1],
                       [0,32767,65535,65536])}

def pack_alias_bytes(values,bits):
    return [byte for value in values for byte in
            (value & ((1<<bits)-1)).to_bytes(bits//8,"big")]

def pack_alias_oracle(a,b,bits,source_signed,dest_signed,initial_sat):
    # ISA scalar definition, independent of execute_vector_pack and JIT output:
    # interpret each SOURCE element, clamp into the narrower destination range,
    # concatenate A then B, and OR any clamp into sticky SAT. No backend is oracle.
    out_bits=bits//2
    low=-(1<<(out_bits-1)) if dest_signed else 0
    high=(1<<(out_bits-1))-1 if dest_signed else (1<<out_bits)-1
    packed=[];sat=initial_sat
    for original in a+b:
        raw=original & ((1<<bits)-1)
        value=raw-(1<<bits) if source_signed and raw & (1<<(bits-1)) else raw
        narrowed=max(low,min(high,value));sat |= int(narrowed!=value)
        packed.extend((narrowed & ((1<<out_bits)-1)).to_bytes(out_bits//8,"big"))
    return (sat,)+tuple(int.from_bytes(bytes(packed[i:i+4]),"big") for i in range(0,16,4))

def pack_alias_readback(vd):
    # VR5 is separate from VD/VA/VB (1..3). mfvscr must not destroy the
    # vector being measured, and stores use independent aligned scratch slots.
    return [mfvscr(5),li(3,OFF+0x20),stvx(5,1,3),lwz(5,OFF+0x2C,1),
            li(3,OFF+0x30),stvx(vd,1,3),lwz(6,OFF+0x30,1),
            lwz(7,OFF+0x34,1),lwz(8,OFF+0x38,1),lwz(9,OFF+0x3C,1)]

PACK_ALIAS=[]
PACK_ALIAS_ORACLES={}
for _op,_xo,_bits,_src_signed,_dst_signed in _PACK_ALIAS_FORMS:
    _lanes=128//_bits
    _safe_a=list(range(1,_lanes+1));_safe_b=list(range(_lanes+1,2*_lanes+1))
    for _profile,_initial,_a,_b in (("safe0",0,_safe_a,_safe_b),
            ("clamp0",0,*_PACK_ALIAS_CLAMP[_bits]),("safe1",1,_safe_a,_safe_b)):
        for _alias,_vd,_va,_vb in _PACK_ALIAS_REGS:
            _name="av_pack_alias_"+_op+"_"+_profile+"_"+_alias
            _words=set_vscr(_initial)+[branch_rel(8),0x60000000]
            _words+=load_bytes(_va,pack_alias_bytes(_a,_bits))
            if _va!=_vb:_words+=load_bytes(_vb,pack_alias_bytes(_b,_bits))
            _words+=[vx(_vd,_va,_vb,_xo)]+pack_alias_readback(_vd)
            p(_name,_words,_op+": "+_profile+" "+_alias+"; full16-byte result +sticky VSCR ISA oracle")
            PACK_ALIAS.append(PASS[-1])
            PACK_ALIAS_ORACLES[_name]=pack_alias_oracle(_a,_a if _va==_vb else _b,
                _bits,_src_signed,_dst_signed,_initial)

def emit_pack_alias_oracles():
    print("pack_alias_oracle_expected() {")
    print('    case "$1" in')
    for name,expected in PACK_ALIAS_ORACLES.items():
        print('        %s) echo "%s" ;;'%(name," ".join(H(x) for x in expected)))
    print("    esac")
    print("}")

def emit_pack_alias_block():
    print("# ==== Saturating pack alias matrix (gen-altivec-vectors.py --pack-alias-only) ====")
    for name,hexwords,comment in PACK_ALIAS:
        print("# "+comment);print('T_%s="%s"'%(name,hexwords));print("TEST_ORDER+=(%s)"%name)
    emit_pack_alias_oracles()
    print("# ==== End saturating pack alias matrix ====")

# #3089 (part of #3088): source/destination equality is legal for merge and signed unpack.
# ALTIVECPEM Rev.3 Chapter6 pp.6-89..94 and6-172..176 (32-bit AltiVec):
# interleave the selected architectural halves, or sign-extend each selected
# source element. These byte/scalar oracles never call an emulator backend.
# Include low forms because the same interpreter templates instantiate them;
# this bounded corpus does not establish general vector/context-switch conformance.
MERGE_UNPACK_CASES=[]
_MU_MERGES=(("vmrghb",12,1,False),("vmrghh",76,2,False),("vmrghw",140,4,False),
            ("vmrglb",268,1,True),("vmrglh",332,2,True),("vmrglw",396,4,True))
_MU_UNPACKS=(("vupkhsb",526,1,False),("vupkhsh",590,2,False),
            ("vupklsb",654,1,True),("vupklsh",718,2,True))
_MU_STATES=(("clear",0,0xA5C39E71),("set",0x10001,0x5A3C618E))

def merge_unpack_oracle(a,b,width,low,unpack):
    start=8 if low else 0
    if unpack:
        return b''.join(int.from_bytes(b[i:i+width],'big',signed=True)
                        .to_bytes(2*width,'big',signed=True)
                        for i in range(start,start+8,width))
    return b''.join(a[i:i+width]+b[i:i+width]
                    for i in range(start,start+8,width))

def merge_unpack_readback(vd):
    # VR4/5 are scratch, disjoint from VD/VA/VB (1..3). Read result and
    # physical source registers AFTER the operation, including the expected
    # destination replacement when an input aliases VD. mfvscr cannot destroy
    # any measured vector. All three full vectors, VSCR and CR reach GPRs.
    out=[mfvscr(5),li(3,OFF+0x20),stvx(5,1,3),lwz(5,OFF+0x2c,1)]
    for reg,first in ((vd,6),(1,10),(3,14)):
        out += [li(3,OFF+0x30),stvx(reg,1,3)]
        out += [lwz(first+i,OFF+0x30+4*i,1) for i in range(4)]
    return out+[mfcr(18)]

def merge_unpack_words(data):
    return tuple(int.from_bytes(data[i:i+4],'big') for i in range(0,16,4))

for _op,_xo,_width,_low in _MU_MERGES+_MU_UNPACKS:
    _unpack=_op.startswith('vupk')
    _aliases=(("distinct",2,1,3),("d_b",3,1,3)) if _unpack else _PACK_ALIAS_REGS
    # Selected high AND low halves each contain sign boundaries. Distinct
    # half/source patterns expose wrong half, source or element selection.
    if _width==1:
        _a=bytes([0x80,0x7f,0,0xff,0x19,0xa5,0x62,0xd3,
                  0xff,0,0x7f,0x80,0x4e,0xb1,0x27,0xc8])
        _b=bytes([0x7f,0x80,0xff,0,0xe2,0x35,0x94,0x6b,
                  0x80,0xff,0,0x7f,0xa7,0x58,0xdb,0x24])
    elif _width==2:
        _a=bytes.fromhex('8000 7fff 0000 ffff ffff 0000 7fff 8000')
        _b=bytes.fromhex('7fff 8000 ffff 0000 8000 ffff 0000 7fff')
    else:
        _a=bytes.fromhex('10234567 89abcdef fedcba98 76543210')
        _b=bytes.fromhex('a1b2c3d4 e5f60718 293a4b5c 6d7e8f90')
    for _state,_vscr,_cr in _MU_STATES:
        for _alias,_vd,_va,_vb in _aliases:
            _regs={1:_a,3:_b}
            _input_a=_regs[_va];_input_b=_regs[_vb]
            _result=merge_unpack_oracle(_input_a,_input_b,_width,_low,_unpack)
            _expected_regs=dict(_regs);_expected_regs[_vd]=_result
            _words=set_vscr(_vscr)
            for _reg,_data in _regs.items(): _words+=load_bytes(_reg,list(_data))
            _words += [lis(3,_cr>>16),ori(3,_cr&0xffff),mtcrf_all(3),branch_rel(8),0x60000000]
            _target_index=len(_words)
            # Unpack reserves VA=0; only VB is an architectural input.
            _target=vx(_vd,0 if _unpack else _va,_vb,_xo)
            _words += [_target]+merge_unpack_readback(_vd)
            _expected=(_vscr,)+merge_unpack_words(_result)+merge_unpack_words(_expected_regs[1])+merge_unpack_words(_expected_regs[3])+(_cr,)
            _name='av_merge_unpack_'+_op+'_'+_state+'_'+_alias
            p(_name,_words,_op+': '+_state+' '+_alias+'; literal result/surviving VR1,VR3/VSCR/CR')
            MERGE_UNPACK_CASES.append(dict(name=_name,op=_op,xo=_xo,default_bridge=_unpack,
                skip_env="NS_JIT_SKIP_VXO",skip_value=_xo,
                target=_target,target_pc=0x10004000+4*_target_index,
                hex=PASS[-1][1],expected=dict(zip(range(5,19),_expected))))

def emit_merge_unpack_oracles():
    print('merge_unpack_oracle_expected() {')
    print('    case "$1" in')
    for case in MERGE_UNPACK_CASES:
        fields=' '.join('GPR%d=%08X'%(reg,value) for reg,value in case['expected'].items())
        print('        %s) echo "%s" ;;'%(case['name'],fields))
    print('    esac')
    print('}')

def emit_merge_unpack_block():
    print('# ==== Merge/unpack alias matrix (gen-altivec-vectors.py --merge-unpack-only) ====')
    for case in MERGE_UNPACK_CASES:
        print('T_%s="%s"'%(case['name'],case['hex']))
        print('TEST_ORDER+=(%s)'%case['name'])
    emit_merge_unpack_oracles()
    print('# ==== End merge/unpack alias matrix ====')

# #3091 (part of #3088): independent 32-bit G4/7400 byte-array oracles. ALTIVECPEM Rev.3
# Chapter 6: vperm 6-112, vsldoi 6-136, vslo 6-138, vsro 6-153.
# This bounded enabled-vector arithmetic corpus establishes neither guest boot
# nor vector-unavailable exception/context-switch behavior. Whole-vector vsl/vsr
# have a separate undefined-control condition and are deliberately absent.
PERMUTE_SHIFT_CASES=[]
_ALIAS_VRS=(1,2,3,6)  # VR4/5 remain setup/readback scratch.
_PS_STATES=(("sat",1,0xA5C39E71),("nj",0x10000,0x5A3C618E))

def equality_partitions(size, prefix=(0,)):
    # Restricted-growth strings enumerate each realizable equality partition
    # exactly once. D,A,B[,C] map to actual registers, never conflicting seeds.
    if len(prefix)==size:
        yield prefix
    else:
        for value in range(max(prefix)+2):
            yield from equality_partitions(size,prefix+(value,))

def permute_shift_oracle(op,a,b,c=None,count=None):
    # Architectural byte order: byte zero is the most significant byte.
    # Read immutable pre-instruction values; no emulator supplies expectations.
    if op=='vperm':
        return bytes((a+b)[selector & 31] for selector in c)
    if op=='vsldoi':
        return (a+b)[count:count+16]
    shift=(b[15]>>3)&15  # VB[121:124], all other count bits ignored.
    if op=='vsro':
        return bytes(shift)+a[:16-shift]
    if op=='vslo':
        return a[shift:]+bytes(shift)
    raise ValueError(op)

def full_alias_readback():
    out=[mfvscr(5),li(3,OFF+0x20),stvx(5,1,3),lwz(5,OFF+0x2c,1)]
    for reg,first in zip(_ALIAS_VRS,(6,10,14,18)):
        out += [li(3,OFF+0x30),stvx(reg,1,3)]
        out += [lwz(first+i,OFF+0x30+4*i,1) for i in range(4)]
    return out+[mfcr(22)]

for _op,_xo,_arity in (("vperm",43,4),("vsldoi",44,3),
                        ("vsro",1100,3),("vslo",1036,3)):
    for _partition in equality_partitions(_arity):
        _allocated=tuple(_ALIAS_VRS[index] for index in _partition)
        _vd,_va,_vb=_allocated[:3]
        for _profile in range(3 if _op=='vperm' else 16):
            for _state,_vscr,_cr in _PS_STATES:
                # All physical registers get one distinctive initial image,
                # including inactive registers. Vperm profiles vary table data
                # as well as selectors: C=A/B remains distinct across profiles.
                _regs={reg:bytes((17+53*j+29*i+47*_profile+(i*i*7))&255
                                for i in range(16))
                       for j,reg in enumerate(_ALIAS_VRS)}
                if _op=='vperm':
                    _vc=_allocated[3]
                    if _vc not in (_va,_vb):
                        _selectors=((0,15,16,31,3,20,9,26,7,24,13,18,1,30,11,22),
                                    (31,16,15,0,29,2,19,12,25,6,23,8,17,14,27,4),
                                    (5,21,10,28,0,31,16,15,2,18,12,26,7,23,9,29))
                        _regs[_vc]=bytes(value|(((i+_profile)%8)<<5)
                                         for i,value in enumerate(_selectors[_profile]))
                    _target=va(_vd,_va,_vb,_vc,_xo)
                elif _op=='vsldoi':
                    _target=va(_vd,_va,_vb,_profile,_xo)
                else:
                    # Set the shared physical count/data image BEFORE reading
                    # VA. If VA=VB, a second independent seed would be impossible.
                    # Complement ignored bits 0..2/7 between the two state seeds.
                    _count=bytearray(_regs[_vb])
                    _count[15]=(_profile<<3)|(0x87 if _state=='sat' else 0)
                    _regs[_vb]=bytes(_count)
                    _target=vx(_vd,_va,_vb,_xo)
                _result=permute_shift_oracle(_op,_regs[_va],_regs[_vb],
                         _regs[_allocated[3]] if _arity==4 else None,_profile)
                _after=dict(_regs);_after[_vd]=_result
                _words=set_vscr(_vscr)
                for _reg in _ALIAS_VRS:
                    _words+=load_bytes(_reg,list(_regs[_reg]))
                _words += [lis(3,_cr>>16),ori(3,_cr&0xffff),mtcrf_all(3),
                           branch_rel(8),0x60000000]
                _target_index=len(_words)
                _words += [_target]+full_alias_readback()
                # Both setup and target/readback blocks are below the harness's
                # 128-instruction bound; isolate the exact target at block +0.
                assert _target_index<128 and len(_words)-_target_index<128
                _expected=(_vscr,)+tuple(value for reg in _ALIAS_VRS
                            for value in merge_unpack_words(_after[reg]))+(_cr,)
                _alias=''.join(str(value) for value in _partition)
                _name='av_permute_shift_%s_%s_p%02d_%s'%(_op,_alias,_profile,_state)
                p(_name,_words,_op+': '+_alias+'; all physical VR1,2,3,6/VSCR/CR')
                PERMUTE_SHIFT_CASES.append(dict(name=_name,op=_op,xo=_xo,
                    default_bridge=_op in ('vsro','vslo'),
                    skip_env='NS_JIT_SKIP_VAO' if _op in ('vperm','vsldoi') else 'NS_JIT_SKIP_VXO',
                    skip_value=_xo,target=_target,target_pc=0x10004000+4*_target_index,
                    hex=PASS[-1][1],expected=dict(zip(range(5,23),_expected))))
assert len(PERMUTE_SHIFT_CASES)==570
assert len({case['hex'] for case in PERMUTE_SHIFT_CASES})==570

def emit_permute_shift_oracles():
    print('permute_shift_oracle_expected() {')
    print('    case "$1" in')
    for case in PERMUTE_SHIFT_CASES:
        fields=' '.join('GPR%d=%08X'%(reg,value) for reg,value in case['expected'].items())
        print('        %s) echo "%s" ;;'%(case['name'],fields))
    print('    esac')
    print('}')

def emit_permute_shift_block():
    print('# ==== Permute/shift alias matrix (gen-altivec-vectors.py --permute-shift-only) ====')
    for case in PERMUTE_SHIFT_CASES:
        print('T_%s="%s"'%(case['name'],case['hex']))
        print('TEST_ORDER+=(%s)'%case['name'])
    emit_permute_shift_oracles()
    print('# ==== End permute/shift alias matrix ====')

# #3094. ALTIVECPEM Rev. 3, pp. 6-113, 6-119, 6-121, 6-171, 6-174.
# Use the individual instruction definitions in architectural byte order.
_PIXEL_MODULO_FORMS = (
    ('vpkpx', 782, 3), ('vupkhpx', 846, 2), ('vupklpx', 974, 2),
    ('vpkuhum', 14, 3), ('vpkuwum', 78, 3),
)
_PIXEL_IMAGES = tuple(bytes.fromhex(image) for image in (
    '01 08 10 18 80 ff 00 ff 7f 80 7f 07 00 07 08 1f',
    '80 00 7f ff ff ff 00 00 04 00 03 e0 00 1f 84 21',
    'fe 12 34 56 03 ab cd ef 02 f8 87 08 ff 00 ff 00',
    '9a 01 23 45 67 89 ab cd ef dc ba 98 76 54 32 10',
))


def pixel_modulo_oracle(op, a, b):
    if op == 'vpkpx':
        source = a + b
        packed = []
        for i in range(0, 32, 4):
            alpha, red, green, blue = source[i:i + 4]
            pixel = (alpha % 2) * 32768 + (red // 8) * 1024 + (green // 8) * 32 + blue // 8
            packed.append(pixel.to_bytes(2, 'big'))
        return b''.join(packed)
    if op in ('vupkhpx', 'vupklpx'):
        source = b[:8] if op == 'vupkhpx' else b[8:]
        unpacked = bytearray()
        for i in range(0, 8, 2):
            pixel = int.from_bytes(source[i:i + 2], 'big')
            unpacked.extend((255 * (pixel // 32768), (pixel // 1024) % 32,
                             (pixel // 32) % 32, pixel % 32))
        return bytes(unpacked)
    if op == 'vpkuhum':
        return (a + b)[1::2]
    if op == 'vpkuwum':
        source = a + b
        return b''.join(source[i + 2:i + 4] for i in range(0, 32, 4))
    raise ValueError(op)


def pixel_modulo_cases():
    for op, xo, arity in _PIXEL_MODULO_FORMS:
        for partition in equality_partitions(arity):
            allocated = tuple(_ALIAS_VRS[index] for index in partition)
            vd, vb = allocated[0], allocated[-1]
            va = allocated[1] if arity == 3 else 0
            for profile, (state, vscr, cr) in enumerate(_PS_STATES):
                # Seed physical registers once so aliased inputs share an image.
                images = {reg: _PIXEL_IMAGES[(i + profile) % len(_PIXEL_IMAGES)]
                          for i, reg in enumerate(_ALIAS_VRS)}
                after = dict(images)
                after[vd] = pixel_modulo_oracle(op, images.get(va), images[vb])
                words = set_vscr(vscr)
                for reg in _ALIAS_VRS:
                    words += load_bytes(reg, list(images[reg]))
                words += [lis(3, cr >> 16), ori(3, cr & 0xffff), mtcrf_all(3),
                          branch_rel(8), 0x60000000]
                target_index = len(words)
                target = vx(vd, va, vb, xo)
                words += [target] + full_alias_readback()
                assert target_index < 128 and len(words) - target_index < 128
                alias = ''.join(map(str, partition))
                expected = (vscr,) + tuple(value for reg in _ALIAS_VRS
                                           for value in merge_unpack_words(after[reg])) + (cr,)
                yield dict(name=f'av_pixel_modulo_{op}_{alias}_{state}', op=op,
                           default_bridge=False, skip_env='NS_JIT_SKIP_VXO',
                           skip_value=xo, target=target, target_pc=0x10004000 + 4 * target_index,
                           hex=' '.join(map(H, words)), expected=dict(zip(range(5, 23), expected)))


PIXEL_MODULO_CASES = list(pixel_modulo_cases())
assert len(PIXEL_MODULO_CASES) == len({case['hex'] for case in PIXEL_MODULO_CASES}) == 38


def emit_pixel_modulo_block():
    print('# ==== Pixel/modulo alias matrix (gen-altivec-vectors.py --pixel-modulo-only) ====')
    for case in PIXEL_MODULO_CASES:
        print('T_%s="%s"' % (case['name'], case['hex']))
        print('TEST_ORDER+=(%s)' % case['name'])
    print('pixel_modulo_oracle_expected() {')
    print('    case "$1" in')
    for case in PIXEL_MODULO_CASES:
        fields = ' '.join('GPR%d=%08X' % (reg, value) for reg, value in case['expected'].items())
        print('        %s) echo "%s" ;;' % (case['name'], fields))
    print('    esac')
    print('}')
    print('# ==== End pixel/modulo alias matrix ====')


# ALTIVECPEM Rev. 3 Chapter 6, pp. 6-32 through 6-34, 6-36, 6-38 and 6-40.
_SAT_ADD_FORMS = (
    ('vaddsbs', 768, 1, True), ('vaddshs', 832, 2, True),
    ('vaddsws', 896, 4, True), ('vaddubs', 512, 1, False),
    ('vadduhs', 576, 2, False), ('vadduws', 640, 4, False),
)


def vector_state_case(target, images, after, vscr, cr, expected_vscr, expected_cr,
                      *, setup=(), following=(), extra_readback=()):
    words = set_vscr(vscr)
    for reg in _ALIAS_VRS:
        words += load_bytes(reg, list(images[reg]))
    words += [lis(3, cr >> 16), ori(3, cr & 0xffff), mtcrf_all(3)]
    words.extend(setup)
    words += [branch_rel(8), 0x60000000]
    target_index = len(words)
    words.append(target)
    words.extend(following)
    words += full_alias_readback()
    words.extend(extra_readback)
    assert target_index < 128 and len(words) - target_index < 128
    expected = (expected_vscr,) + tuple(value for reg in _ALIAS_VRS
                                        for value in merge_unpack_words(after[reg])) + (expected_cr,)
    return dict(target=target, target_pc=0x10004000 + 4 * target_index,
                hex=' '.join(map(H, words)), expected=dict(zip(range(5, 23), expected)))


def sat_state_cases(kind, op, target, partition, profile, images, after, saturated,
                    *, default_bridge=True, skip_env=None, skip_value=None):
    alias = ''.join(map(str, partition))
    extra = {}
    if skip_env is not None:
        extra['skip_env'] = skip_env
        extra['skip_value'] = skip_value
    for sat in (0, 1):
        for nj in (0, 1):
            vscr = (nj << 16) | sat
            cr = 0xA5C39E71 if sat != nj else 0x5A3C618E
            yield dict(name=f'av_sat_{kind}_{op}_{alias}_{profile}_{sat}{nj}', op=op,
                       default_bridge=default_bridge, **extra,
                       **vector_state_case(target, images, after, vscr, cr, vscr | saturated, cr))


def sat_binary_state_cases(kind, op, xo, partition, profile, images, after, saturated,
                           *, default_bridge=True):
    vd, va, vb = (_ALIAS_VRS[index] for index in partition)
    yield from sat_state_cases(
        kind, op, vx(vd, va, vb, xo), partition, profile, images, after, saturated,
        default_bridge=default_bridge,
        skip_env=None if default_bridge else 'NS_JIT_SKIP_VXO',
        skip_value=None if default_bridge else xo)


def saturated_add_cases():
    for op, xo, width, signed in _SAT_ADD_FORMS:
        bits = width * 8
        lo = -(1 << (bits - 1)) if signed else 0
        hi = (1 << (bits - int(signed))) - 1
        lanes = 16 // width
        profiles = ('edge', 'high', 'low') if signed else ('edge', 'high')
        for partition in equality_partitions(3):
            vd, va, vb = (_ALIAS_VRS[index] for index in partition)
            shared = va == vb
            for profile in profiles:
                # Keep early lanes safely in range. The sole clamp lies in the
                # last lane so checking just the first word misses it.
                a = list(range(lanes))
                b = list(range(lanes, 2 * lanes))
                b[0] = 0
                if signed:
                    a[-2], b[-2] = (lo // 2, lo // 2) if shared else (lo + 1, -1)
                a[-1], b[-1] = (hi // 2, hi // 2) if shared else (hi - 1, 1)
                if profile == 'high':
                    a[-1], b[-1] = (hi // 2 + 1, hi // 2 + 1) if shared else (hi, 1)
                elif profile == 'low':
                    a[-1], b[-1] = (lo // 2 - 1, lo // 2 - 1) if shared else (lo, -1)
                if shared:
                    b = a
                sums = [x + y for x, y in zip(a, b)]
                clamped = [min(hi, max(lo, value)) for value in sums]
                assert sum(x != y for x, y in zip(sums, clamped)) == (profile != 'edge')
                images = {reg: bytes((reg * 37 + i) % 256 for i in range(16))
                          for reg in _ALIAS_VRS}
                for reg, operand in ((va, a), (vb, b)):
                    images[reg] = b''.join(value.to_bytes(width, 'big', signed=signed)
                                           for value in operand)
                after = dict(images)
                after[vd] = b''.join(value.to_bytes(width, 'big', signed=signed)
                                     for value in clamped)
                yield from sat_binary_state_cases(
                    'add', op, xo, partition, profile, images, after, sums != clamped,
                    default_bridge=op != 'vaddshs')


SAT_ADD_CASES = list(saturated_add_cases())
assert len(SAT_ADD_CASES) == len({case['hex'] for case in SAT_ADD_CASES}) == 300


# ALTIVECPEM Rev. 3, pp. 6-157 through 6-159, 6-161, 6-163 and 6-165.
_SAT_SUB_FORMS = (
    ('vsubsbs', 1792, 1, True), ('vsubshs', 1856, 2, True),
    ('vsubsws', 1920, 4, True), ('vsububs', 1536, 1, False),
    ('vsubuhs', 1600, 2, False), ('vsubuws', 1664, 4, False),
)


def saturated_subtract_cases():
    for op, xo, width, signed in _SAT_SUB_FORMS:
        bits = width * 8
        lo = -(1 << (bits - 1)) if signed else 0
        hi = (1 << (bits - int(signed))) - 1
        lanes = 16 // width
        profiles = ('edge', 'upper', 'lower') if signed else ('edge', 'lower')
        for partition in equality_partitions(3):
            vd, va, vb = (_ALIAS_VRS[index] for index in partition)
            # Subtracting a register from itself always gives zero. Give
            # shared operands both extremes and expect sticky SAT to hold.
            for profile in ('equal',) if va == vb else profiles:
                a = list(range(lanes, 2 * lanes))
                b = [i % 3 for i in range(lanes)]
                if signed:
                    a[0], b[0] = -5, 7
                if profile == 'equal':
                    a[0], a[1] = lo, hi
                    b = a
                else:
                    a[-2], b[-2] = hi, 0
                    a[-1], b[-1] = lo, 0
                    # Distinguish 0-0 (exact) from 0-1 (clamped) for the
                    # unsigned forms. Both last-lane values are zero.
                    if profile == 'upper':
                        a[-1], b[-1] = hi, -1
                    elif profile == 'lower':
                        a[-1], b[-1] = lo, 1
                differences = [lhs - rhs for lhs, rhs in zip(a, b)]
                clamped = [max(lo, min(hi, value)) for value in differences]
                assert sum(x != y for x, y in zip(differences, clamped)) == (
                    profile in ('upper', 'lower'))
                images = {reg: bytes((reg * 53 + i * 13) % 256 for i in range(16))
                          for reg in _ALIAS_VRS}
                for reg, operand in ((va, a), (vb, b)):
                    images[reg] = b''.join(value.to_bytes(width, 'big', signed=signed)
                                           for value in operand)
                after = dict(images)
                after[vd] = b''.join(value.to_bytes(width, 'big', signed=signed)
                                     for value in clamped)
                yield from sat_binary_state_cases(
                    'sub', op, xo, partition, profile, images, after, differences != clamped,
                    default_bridge=op != 'vsubshs')


SAT_SUB_CASES = list(saturated_subtract_cases())
assert len(SAT_SUB_CASES) == len({case['hex'] for case in SAT_SUB_CASES}) == 228


# ALTIVECPEM Rev. 3, pp. 6-166 through 6-170. Each group ends at
# its destination word. Group sizes are measured in architectural words.
_SAT_SUM_FORMS = (
    ('vsumsws', 1928, 4, 4, True), ('vsum2sws', 1672, 4, 2, True),
    ('vsum4sbs', 1800, 1, 1, True), ('vsum4shs', 1608, 2, 1, True),
    ('vsum4ubs', 1544, 1, 1, False),
)


def sat_lane_bytes(values, width, signed):
    return b''.join(value.to_bytes(width, 'big', signed=signed) for value in values)


def sat_lanes(image, width, signed):
    return [int.from_bytes(image[i:i + width], 'big', signed=signed)
            for i in range(0, 16, width)]


def sat_sum_operands(op, width, stride, signed, hi, lo, shared, profile):
    if shared:
        # Use one bit image for both interpretations. The last shared word
        # also contributes its narrow lanes to the corresponding A group.
        words = [0x01020304, 0x0A01020F, 0x03080304, 0x0B010307]
        if profile == 'upper':
            words[-1] = hi
        elif profile == 'lower':
            words[-1] = 1 << 31
        elif profile == 'cancel':
            words = [hi, hi, -hi, -1]
            return (sat_lane_bytes(words, 4, True),) * 2
        return (sat_lane_bytes(words, 4, False),) * 2

    values = list(range(1, 16 // width + 1))
    if signed:
        values[1] = -2
    if profile in ('lower', 'lower_edge'):
        values[-1] = -sum(values[-stride:-1]) - 5
    addends = [59, 71, 89, 101]
    total = sum(values[-stride:])
    if profile in ('upper_edge', 'upper'):
        addends[-1] = hi - total + int(profile == 'upper')
    elif profile in ('lower_edge', 'lower'):
        addends[-1] = lo - total - int(profile == 'lower')
    elif profile == 'cancel':
        if op == 'vsumsws':
            values = [hi, hi, -hi, -1]
            addends[-1] = -11
        else:
            values[-2:] = [hi, -hi]
    return sat_lane_bytes(values, width, signed), sat_lane_bytes(addends, 4, signed)


def saturated_sum_cases():
    for op, xo, width, group, signed in _SAT_SUM_FORMS:
        lo = -(1 << 31) if signed else 0
        hi = (1 << (32 - int(signed))) - 1
        stride = 4 * group // width
        for partition in equality_partitions(3):
            vd, va, vb = (_ALIAS_VRS[index] for index in partition)
            shared = va == vb
            profiles = ['inside', 'upper']
            if signed:
                profiles.append('lower')
            if not shared:
                profiles.append('upper_edge')
                if signed:
                    profiles.append('lower_edge')
            if op == 'vsumsws' or (op == 'vsum2sws' and not shared):
                profiles.append('cancel')
            for profile in profiles:
                a, b = sat_sum_operands(op, width, stride, signed, hi, lo, shared, profile)
                terms = sat_lanes(a, width, signed)
                addends = sat_lanes(b, 4, signed)
                # Unused destination words are architecturally zero. Compute
                # all groups from the original operands before scoring writes.
                sums = [0] * 4
                for i, end in enumerate(range(group - 1, 4, group)):
                    sums[end] = sum(terms[i * stride:(i + 1) * stride]) + addends[end]
                clamped = [max(lo, min(hi, value)) for value in sums]
                assert sum(x != y for x, y in zip(sums, clamped)) == (
                    profile in ('upper', 'lower'))
                if profile == 'cancel':
                    last_group = terms[-stride:]
                    assert any(addends[-1] + sum(last_group[:i]) > hi
                               for i in range(1, stride))
                images = {reg: bytes((reg * 31 + i * 9) % 256 for i in range(16))
                          for reg in _ALIAS_VRS}
                images[va], images[vb] = a, b
                after = dict(images)
                after[vd] = sat_lane_bytes(clamped, 4, signed)
                yield from sat_binary_state_cases(
                    'sum', op, xo, partition, profile, images, after, sums != clamped,
                    default_bridge=op not in ('vsum4ubs', 'vsum4shs', 'vsum2sws', 'vsumsws'))


SAT_SUM_CASES = list(saturated_sum_cases())
assert len(SAT_SUM_CASES) == len({case['hex'] for case in SAT_SUM_CASES}) == 420


# ALTIVECPEM Rev. 3, pp. 6-79, 6-80, 6-98 and 6-100.
_SAT_MUL_FORMS = (('vmhaddshs', 32), ('vmhraddshs', 33),
                  ('vmsumshs', 41), ('vmsumuhs', 39))
_SAT_MUL_PROFILES = (
    ('inside', ('00010002000300110005000d00170007', '00030004000500100003000100020005',
                '00000001000000070000000200000004', '0004000900010005000e00020006000d')),
    ('mixed', ('80007fff80007fff00017fffc0018000', '80007fff80007fffffffc0003fff7fff',
               '00000000fffe0001fffb7fff80000000', '0001fffeffff00027ffe80017fff8000')),
    ('large', ('7fff7fff000100027ffe7ffd00030004', 'ffc0ffe07ffd7ffe0001000200030004',
               '800080007fff7fff800180027fff7ffe', '7fff800000020001ffff000082008100')),
    ('edges', ('7fff7fff80008000ffffffff40004000', '800080007fff7fff00010001c000c000',
               '00000000000000017fffffff80000000', '7fff7fff800080000001ffffc0004000')),
)


def sat_mul_case(op, xo, profile, partition, images):
    vd, va_reg, vb_reg, vc_reg = (_ALIAS_VRS[i] for i in partition)
    signed = op != 'vmsumuhs'
    width = 2 if xo in (32, 33) else 4
    lo = -(1 << (8 * width - 1)) if signed else 0
    hi = (1 << (8 * width - int(signed))) - 1
    a = sat_lanes(images[va_reg], 2, signed)
    b = sat_lanes(images[vb_reg], 2, signed)
    c = sat_lanes(images[vc_reg], width, signed)
    products = [lhs * rhs for lhs, rhs in zip(a, b)]
    if width == 2:
        # Arithmetic extraction of the high signed product bits rounds
        # toward -infinity. The rounded form adds 2^14 before extraction.
        rounding = 16384 if xo == 33 else 0
        values = [(product + rounding) // 32768 + acc
                  for product, acc in zip(products, c)]
    else:
        values = [products[2 * i] + products[2 * i + 1] + acc
                  for i, acc in enumerate(c)]
    clamped = [max(lo, min(hi, value)) for value in values]
    if profile in ('inside', 'round', 'word_exact'):
        assert values == clamped
    if profile in ('round_clamp', 'word_edges'):
        assert values != clamped
    after = dict(images)
    after[vd] = sat_lane_bytes(clamped, width, signed)
    target = va(vd, va_reg, vb_reg, vc_reg, xo)
    native = op in ('vmhaddshs', 'vmhraddshs', 'vmsumshs')
    yield from sat_state_cases('mul', op, target, partition, profile, images, after,
                               values != clamped, default_bridge=not native,
                               skip_env='NS_JIT_SKIP_VAO' if native else None,
                               skip_value=xo if native else None)


def saturated_multiply_cases():
    for op, xo in _SAT_MUL_FORMS:
        for partition in equality_partitions(4):
            for profile, hex_images in _SAT_MUL_PROFILES:
                images = dict(zip(_ALIAS_VRS, map(bytes.fromhex, hex_images)))
                yield from sat_mul_case(op, xo, profile, partition, images)

        distinct = (0, 1, 2, 3)
        if xo in (32, 33):
            # Products immediately below, at and above both rounding ties.
            # The wide -32768 × -32768 product yields 32768 before adding C.
            a = [1, 1, 1, -1, -1, -1, -32768, -32768]
            b = [16383, 16384, 16385, 16383, 16384, 16385, -32768, -32768]
            for profile, last in (('round', -1), ('round_clamp', 0)):
                operands = (a, b, [0, 0, 0, 0, 0, 0, -1, last])
                images = {_ALIAS_VRS[0]: bytes(range(16))}
                images.update({reg: sat_lane_bytes(values, 2, True)
                               for reg, values in zip(_ALIAS_VRS[1:], operands)})
                yield from sat_mul_case(op, xo, profile, distinct, images)
        else:
            signed = op == 'vmsumshs'
            if signed:
                # Exact signed limits, followed by one unit outside each.
                a = [32767, 32767, -32768, -32768] * 2
                b = [32767] * 8
                targets = [(1 << 31) - 1, -(1 << 31), 1 << 31, -(1 << 31) - 1]
                c = [target - sum(a[2*i+j] * b[2*i+j] for j in (0, 1))
                     for i, target in enumerate(targets)]
            else:
                # Exact upper limit, one-unit excess, a two-product sum
                # wider than 32 bits and exact zero.
                a = b = [65535, 0, 65535, 0, 65535, 65535, 0, 0]
                c = [131070, 131071, 0, 0]
            for profile in ('word_edges', 'word_exact'):
                if profile == 'word_exact':
                    # Keep the boundary results without any clamping lane
                    # so the initially clear SAT bit detects false updates.
                    if signed:
                        c[2] -= 1
                        c[3] += 1
                    else:
                        a = a[:]
                        a[5] = 0
                        c[1:3] = [131070, 131070]
                images = dict(zip(_ALIAS_VRS, (
                    bytes(range(16)), sat_lane_bytes(a, 2, signed),
                    sat_lane_bytes(b, 2, signed), sat_lane_bytes(c, 4, signed))))
                yield from sat_mul_case(op, xo, profile, distinct, images)


SAT_MUL_CASES = list(saturated_multiply_cases())
assert len(SAT_MUL_CASES) == len({case['hex'] for case in SAT_MUL_CASES}) == 992


# ALTIVECPEM Rev. 3, tables 2-3 and 4-3, plus the Chapter 6 VXR definitions.
def integer_compare_operands(kind, width, profile):
    lanes = 16 // width
    sign_bit = 1 << (8 * width - 1)
    mask = 2 * sign_bit - 1
    wanted = [profile in ('all', 'one_no')] * lanes
    if profile in ('one_yes', 'one_no'):
        wanted[-1] = not wanted[-1]
    a, b = [], []
    for i, truth in enumerate(wanted):
        if profile == 'shared' or kind == 'equal':
            left = (mask - i * 143) & mask
            right = left if truth or profile == 'shared' else left ^ 1
        else:
            # Straddle the sign bit so treating signed operands as unsigned,
            # or vice versa, reverses the order. Include equal false lanes.
            low, high = sign_bit + i, sign_bit - 1 - i
            if kind == 'unsigned':
                low, high = high, low
            left, right = (high, low) if truth else (low, high)
            if not truth and i % 2 and i != lanes - 1:
                right = left
        a.append(left)
        b.append(right)
    if profile == 'shared':
        wanted = [kind == 'equal'] * lanes
    return sat_lane_bytes(a, width, False), sat_lane_bytes(b, width, False), wanted


def integer_compare_cases():
    for name, base_xo, kind in (('vcmpequ', 6, 'equal'), ('vcmpgts', 774, 'signed'),
                                ('vcmpgtu', 518, 'unsigned')):
        for offset, width, suffix in ((0, 1, 'b'), (64, 2, 'h'), (128, 4, 'w')):
            op = name + suffix
            mask = (1 << (8 * width)) - 1
            for partition in equality_partitions(3):
                vd, va_reg, vb_reg = (_ALIAS_VRS[i] for i in partition)
                alias = ''.join(map(str, partition))
                profiles = ('shared',) if va_reg == vb_reg else ('all', 'none', 'one_yes', 'one_no')
                for profile in profiles:
                    a, b, wanted = integer_compare_operands(kind, width, profile)
                    signed = kind == 'signed'
                    lhs, rhs = sat_lanes(a, width, signed), sat_lanes(b, width, signed)
                    matches = [x == y if kind == 'equal' else x > y for x, y in zip(lhs, rhs)]
                    assert matches == wanted
                    images = {reg: bytes((reg * 37 + i * 7) % 256 for i in range(16))
                              for reg in _ALIAS_VRS}
                    images[va_reg], images[vb_reg] = a, b
                    after = dict(images)
                    after[vd] = sat_lane_bytes([mask if matched else 0 for matched in matches],
                                               width, False)
                    field = 8 if all(matches) else 2 if not any(matches) else 0
                    for record in (0, 1):
                        xo = base_xo + offset + (record << 10)
                        target = vx(vd, va_reg, vb_reg, xo)
                        for state, vscr, cr in (('sat', 1, 0xA5C39EF1),
                                                ('nj', 0x10000, 0x5A3C61EE)):
                            expected_cr = (cr & ~0xf0) | (field << 4) if record else cr
                            yield dict(
                                name=f'av_int_cmp_{op}_{record}_{alias}_{profile}_{state}',
                                op=op + ('.' if record else ''),
                                default_bridge=bool(record and xo != 1158),
                                skip_env='NS_JIT_SKIP_VXO', skip_value=xo,
                                **vector_state_case(target, images, after, vscr, cr,
                                                    vscr, expected_cr))


INT_COMPARE_CASES = list(integer_compare_cases())
assert len(INT_COMPARE_CASES) == len({case['hex'] for case in INT_COMPARE_CASES}) == 504


# ALTIVECPEM Rev. 3, tables 4-5 and 4-6 and Chapter 6 shift/rotate
# definitions. Whole-vector shifts require a uniform low-three-bit field.
def integer_shift_cases():
    forms = [(op + suffix, xo + 64 * i, width, kind)
             for op, xo, kind in (('vrl', 4, 'rotate'), ('vsl', 260, 'left'),
                                   ('vsr', 516, 'right'), ('vsra', 772, 'arithmetic'))
             for i, (width, suffix) in enumerate(((1, 'b'), (2, 'h'), (4, 'w')))]
    forms.extend((('vsl', 452, 16, 'left'), ('vsr', 708, 16, 'right')))
    for op, xo, width, kind in forms:
        whole = width == 16
        lanes = 16 // width
        bits = width * 8
        mask = (1 << bits) - 1
        sign = (mask + 1) // 2
        # Pack distinct counts into each input to cover the full range
        # without re-running the same count independently for every lane.
        groups = range(8 if whole else max(1, bits // lanes))
        for partition in equality_partitions(3):
            vd, va_reg, vb_reg = (_ALIAS_VRS[i] for i in partition)
            alias = ''.join(map(str, partition))
            for group in groups:
                for state, vscr, cr in ((0, 1, 0xA5C39E71), (1, 0x10000, 0x5A3C618E)):
                    images = {reg: bytes((reg * 29 + i * 17 + state * 79) % 256
                                         for i in range(16)) for reg in _ALIAS_VRS}
                    if whole:
                        # Change the ignored bits independently in every byte.
                        # For VA=VB this one image serves as both data and count.
                        images[vb_reg] = bytes((byte & 248) | group for byte in images[vb_reg])
                        value = int.from_bytes(images[va_reg], 'big')
                        result = [((value << group) & mask) if kind == 'left' else value >> group]
                    else:
                        counts = [(group * lanes + i) % bits for i in range(lanes)]
                        a = [((0x81234567 ^ (i * 0x372A4CCB)) + group * 0x4A217911) & mask
                             for i in range(lanes)]
                        if state:
                            a = [value ^ sign for value in a]
                        b = [(((i * 37 + state * bits) ^ mask) & mask & ~(bits - 1)) | count
                             for i, count in enumerate(counts)]
                        if va_reg == vb_reg:
                            a = b = [(value & ~(bits - 1)) | count
                                     for value, count in zip(a, counts)]
                        images[va_reg] = sat_lane_bytes(a, width, False)
                        images[vb_reg] = sat_lane_bytes(b, width, False)
                        result = []
                        for value, count in zip(a, counts):
                            if kind == 'rotate':
                                # Bit placement keeps the oracle independent
                                # of a two-shift implementation at count zero.
                                shifted = sum(1 << ((bit + count) % bits)
                                              for bit in range(bits) if value >> bit & 1)
                            elif kind == 'left':
                                shifted = value << count
                            elif kind == 'arithmetic':
                                signed = value - (mask + 1) if value & sign else value
                                shifted = signed // (1 << count)
                            else:
                                shifted = value >> count
                            result.append(shifted & mask)
                    after = dict(images)
                    after[vd] = sat_lane_bytes(result, width, False)
                    target = vx(vd, va_reg, vb_reg, xo)
                    yield dict(name=f'av_int_shift_{op}_{alias}_{group}_{state}', op=op,
                               default_bridge=whole, skip_env='NS_JIT_SKIP_VXO', skip_value=xo,
                               **vector_state_case(target, images, after, vscr, cr, vscr, cr))


INT_SHIFT_CASES = list(integer_shift_cases())
assert len(INT_SHIFT_CASES) == len({case['hex'] for case in INT_SHIFT_CASES}) == 600


# ALTIVECPEM Rev. 3 Chapter 6 integer average, extrema and add/subtract.
def integer_lane_value(kind, lhs, rhs, mask):
    if kind == 'avg':
        return (lhs + rhs + 1) // 2
    if kind == 'max':
        return max(lhs, rhs)
    if kind == 'min':
        return min(lhs, rhs)
    if kind == 'addm':
        return (lhs + rhs) & mask
    if kind == 'subm':
        return (lhs - rhs) & mask
    if kind == 'addc':
        return int(lhs + rhs > mask)
    if kind == 'subc':
        return int(lhs >= rhs)  # complement of borrow, including equality
    raise ValueError(kind)


def integer_lane_cases():
    forms = [(f'v{kind}{sign}{suffix}', xo + 64 * i, width, sign == 's', kind)
             for kind, sign, xo in (('avg', 's', 1282), ('avg', 'u', 1026), ('max', 's', 258),
                                    ('max', 'u', 2), ('min', 's', 770), ('min', 'u', 514))
             for i, (width, suffix) in enumerate(((1, 'b'), (2, 'h'), (4, 'w')))]
    forms += [(f'v{op}u{suffix}m', xo + 64 * i, width, False, op + 'm')
              for op, xo in (('add', 0), ('sub', 1024))
              for i, (width, suffix) in enumerate(((1, 'b'), (2, 'h'), (4, 'w')))]
    forms += [('vaddcuw', 384, 4, False, 'addc'), ('vsubcuw', 1408, 4, False, 'subc')]
    for op, xo, width, signed, kind in forms:
        sign_bit = 1 << (8 * width - 1)
        mask = (sign_bit << 1) - 1
        lo, hi = (-sign_bit, sign_bit - 1) if signed else (0, mask)
        if signed:
            varied = ((-2, -1), (1, 2), (0, -1), (lo, lo + 1))
        elif kind in ('addm', 'subm', 'addc', 'subc'):
            # Distinguish exact all-ones from one-unit unsigned wrap, and
            # complement-of-borrow both where A < B and when A == B.
            varied = ((hi, 1), (hi, 0), (0, 1), (sign_bit - 1, sign_bit))
        else:
            varied = ((hi, hi - 1), (sign_bit - 1, sign_bit), (1, 2), (sign_bit, sign_bit - 1))
        profiles = (((lo, lo), (hi, hi), (lo, hi), (hi, lo)), varied)
        for partition in equality_partitions(3):
            vd, va_reg, vb_reg = (_ALIAS_VRS[i] for i in partition)
            alias = ''.join(map(str, partition))
            for profile, vscr, cr in ((0, 1, 0xA5C39E71), (1, 0x10000, 0x5A3C618E)):
                pairs = profiles[profile]
                a, b = zip(*(pairs[i % len(pairs)] for i in range(16 // width)))
                if va_reg == vb_reg:
                    b = a
                expected = [integer_lane_value(kind, lhs, rhs, mask) for lhs, rhs in zip(a, b)]
                images = {reg: bytes((reg * 46 + i * 13 + profile * 31) % 256
                                     for i in range(16)) for reg in _ALIAS_VRS}
                images[va_reg] = sat_lane_bytes(a, width, signed)
                images[vb_reg] = sat_lane_bytes(b, width, signed)
                after = dict(images)
                after[vd] = sat_lane_bytes(expected, width, signed)
                target = vx(vd, va_reg, vb_reg, xo)
                yield dict(name=f'av_int_lane_{op}_{alias}_{profile}', op=op,
                           default_bridge=(kind == 'avg' and not signed and op != 'vavgub') or kind in ('addc', 'subc'),
                           skip_env='NS_JIT_SKIP_VXO', skip_value=xo,
                           **vector_state_case(target, images, after, vscr, cr, vscr, cr))


INT_LANE_CASES = list(integer_lane_cases())
assert len(INT_LANE_CASES) == len({case['hex'] for case in INT_LANE_CASES}) == 260


def logical_splat_images(profile):
    # Independent bit patterns expose all A/B/C combinations in the first
    # byte when sources differ. The remaining bytes distinguish lane order.
    return {reg: bytes([seed ^ (0xff if profile else 0)] +
                       [(seed + i * (reg * 2 + 1) + profile * 17) % 256
                        for i in range(1, 16)])
            for reg, seed in zip(_ALIAS_VRS, (0xaa, 0xcc, 0xf0, 0x95))}


def logical_splat_case(name, op, target, images, vd, result, profile, skip_env, xo):
    vscr, cr = ((1, 0xA5C39E71), (0x10000, 0x5A3C618E))[profile]
    after = dict(images)
    after[vd] = result
    return dict(name=f'av_logical_splat_{name}_{profile}', op=op, default_bridge=False,
                skip_env=skip_env, skip_value=xo,
                **vector_state_case(target, images, after, vscr, cr, vscr, cr))


def logical_cases():
    # ALTIVECPEM Rev. 3, 6-41, 6-42, 6-110, 6-111, 6-133, 6-177.
    # The truth table index lists A first and the select bit C last.
    forms = (('vand', 1028, '0001'), ('vandc', 1092, '0010'), ('vor', 1156, '0111'),
             ('vxor', 1220, '0110'), ('vnor', 1284, '1000'), ('vsel', 42, '00011011'))
    for op, xo, truth in forms:
        select = op == 'vsel'
        for partition in equality_partitions(4 if select else 3):
            vd, *sources = (_ALIAS_VRS[i] for i in partition)
            alias = ''.join(map(str, partition))
            target = va(vd, *sources, xo) if select else vx(vd, *sources, xo)
            skip_env = 'NS_JIT_SKIP_VAO' if select else 'NS_JIT_SKIP_VXO'
            for profile in range(2):
                images = logical_splat_images(profile)
                result = bytearray()
                for values in zip(*(images[src] for src in sources)):
                    value = 0
                    for bit in range(8):
                        index = int(''.join(str((byte >> bit) & 1) for byte in values), 2)
                        value |= int(truth[index]) << bit
                    result.append(value)
                yield logical_splat_case(f'{op}_{alias}', op, target, images, vd,
                                         bytes(result), profile, skip_env, xo)


def splat_cases():
    # ALTIVECPEM Rev. 3, 6-140 through 6-145. Use defined element
    # indexes only, and preserve the reserved zero VB on immediate forms.
    vd, other = _ALIAS_VRS[:2]
    for width, size, lane_xo, imm_xo in ((1, 'b', 524, 780), (2, 'h', 588, 844), (4, 'w', 652, 908)):
        lanes = 16 // width
        for profile in range(2):
            images = logical_splat_images(profile)
            op = 'vsplt' + size
            for vb in (other, vd):
                for index in range(lanes):
                    target = vx(vd, index, vb, lane_xo)
                    lane = images[vb][width * index:width * (index + 1)]
                    yield logical_splat_case(f'{op}_{vb}_{index}', op, target, images, vd,
                                             lane * lanes, profile, 'NS_JIT_SKIP_VXO', lane_xo)
            op = 'vspltis' + size
            for immediate in range(-16, 16):
                target = vx(vd, immediate & 31, 0, imm_xo)
                lane = immediate.to_bytes(width, 'big', signed=True)
                yield logical_splat_case(f'{op}_{immediate}', op, target, images, vd,
                                         lane * lanes, profile, 'NS_JIT_SKIP_VXO', imm_xo)


LOGICAL_SPLAT_CASES = list(logical_cases()) + list(splat_cases())
assert len(LOGICAL_SPLAT_CASES) == len({case['hex'] for case in LOGICAL_SPLAT_CASES}) == 384


def integer_product_images(width, profile, partition):
    high = 1 << (8 * width - 1)
    mask = 2 * high - 1
    left = (high, 2, mask, 4, high + 1, 6, high - 1, 8,
            mask - 1, 10, 0, 12, high + 4, 14, high - 3, 16)
    right = (mask, high, 3, high - 1, mask - 1, high + 2, 5, 0,
             7, high + 6, 9, mask - 2, 11, high - 4, 13, 19)
    images = {reg: bytes((reg * 41 + i * 67 + 23 * profile) % 256 for i in range(16))
              for reg in _ALIAS_VRS}
    # Vary which high-bit values fall under each architectural parity.
    # A shared physical register gets one byte image for all its readers.
    for source, pattern in zip(partition[1:3], (left, right)):
        values = pattern[profile:] + pattern[:profile]
        images[_ALIAS_VRS[source]] = sat_lane_bytes(values[:16 // width], width, False)
    if len(partition) == 4 and partition[3] not in partition[1:3]:
        addends = (0xffffffff, 0, 0x7fffffff, 0x80000000)
        words = addends[profile:] + addends[:profile]
        images[_ALIAS_VRS[partition[3]]] = sat_lane_bytes(words, 4, False)
    return images


def integer_product_lanes(image, width, signed):
    return [int.from_bytes(image[i:i + width], 'big', signed=signed)
            for i in range(0, 16, width)]


def integer_product_case(op, partition, profile, images, result, xo):
    vd, *sources = (_ALIAS_VRS[i] for i in partition)
    is_va = len(partition) == 4
    target = va(vd, *sources, xo) if is_va else vx(vd, *sources, xo)
    vscr = (0, 1, 0x10000, 0x10001)[profile]
    cr = (0xA5C39E71, 0x5A3C618E)[profile % 2]
    after = dict(images)
    after[vd] = result
    alias = ''.join(map(str, partition))
    return dict(name=f'av_int_multiply_{op}_{alias}_{profile}', op=op,
                default_bridge=is_va and op not in ('vmsumuhm', 'vmladduhm'),
                skip_env='NS_JIT_SKIP_VAO' if is_va else 'NS_JIT_SKIP_VXO', skip_value=xo,
                **vector_state_case(target, images, after, vscr, cr, vscr, cr))


def widening_product_cases():
    # ALTIVECPEM Rev. 3, 6-101 through 6-108. Choose architectural lane
    # parity before forming full-width products in architectural order.
    for parity, letter, parity_xo in ((0, 'e', 512), (1, 'o', 0)):
        for signed, sign, sign_xo in ((True, 's', 256), (False, 'u', 0)):
            for width, size, width_xo in ((1, 'b', 0), (2, 'h', 64)):
                op = 'vmul' + letter + sign + size
                xo = parity_xo + sign_xo + width_xo + 8
                for partition in equality_partitions(3):
                    _, a, b = (_ALIAS_VRS[i] for i in partition)
                    for profile in range(4):
                        images = integer_product_images(width, profile, partition)
                        left = integer_product_lanes(images[a], width, signed)
                        right = integer_product_lanes(images[b], width, signed)
                        products = [x * y for x, y in zip(left, right)]
                        selected = products[parity::2]
                        assert selected != products[1 - parity::2]
                        result = sat_lane_bytes(selected, width * 2, signed)
                        yield integer_product_case(op, partition, profile, images, result, xo)


def modular_product_cases():
    # ALTIVECPEM Rev. 3, 6-88, 6-95, 6-96, 6-98 and 6-99. Accumulate
    # exact products per output lane and retain only the low result bits.
    forms = (('vmladduhm', 34, 2, 2, False, False), ('vmsummbm', 37, 1, 4, True, False),
             ('vmsumshm', 40, 2, 4, True, True), ('vmsumubm', 36, 1, 4, False, False),
             ('vmsumuhm', 38, 2, 4, False, False))
    for op, xo, width, out_width, a_signed, b_signed in forms:
        group = out_width // width
        modulus = 1 << (8 * out_width)
        for partition in equality_partitions(4):
            _, a, b, c = (_ALIAS_VRS[i] for i in partition)
            for profile in range(4):
                images = integer_product_images(width, profile, partition)
                left = integer_product_lanes(images[a], width, a_signed)
                right = integer_product_lanes(images[b], width, b_signed)
                products = [x * y for x, y in zip(left, right)]
                addends = integer_product_lanes(images[c], out_width, False)
                sums = [(addend + sum(products[k * group:(k + 1) * group])) % modulus
                        for k, addend in enumerate(addends)]
                result = sat_lane_bytes(sums, out_width, False)
                yield integer_product_case(op, partition, profile, images, result, xo)


INT_MULTIPLY_CASES = list(widening_product_cases()) + list(modular_product_cases())
assert len(INT_MULTIPLY_CASES) == len({case['hex'] for case in INT_MULTIPLY_CASES}) == 460


# ALTIVECPEM Rev. 3 section 3.2.1.2 and pp. 6-51, 6-53, 6-57 and 6-58.
def fp_compare_key(bits, nj):
    magnitude = bits & 0x7fffffff
    if magnitude > 0x7f800000:
        return None  # NaNs are unordered, including equal input payloads.
    if nj and magnitude < 0x00800000:
        return 0
    # Binary32 magnitude bits increase in numerical magnitude. Both
    # signed zeros have key zero, and negating the key reflects the bound.
    return -magnitude if bits & 0x80000000 else magnitude


def fp_compare_word(op, a_bits, b_bits, nj):
    a, b = fp_compare_key(a_bits, nj), fp_compare_key(b_bits, nj)
    if a is None or b is None:
        return 0xc0000000 if op == 'vcmpbfp' else 0
    if op == 'vcmpbfp':
        return (int(a > b) << 31) | (int(a < -b) << 30)
    passed = {'vcmpeqfp': a == b, 'vcmpgefp': a >= b, 'vcmpgtfp': a > b}[op]
    return 0xffffffff if passed else 0


def fp_compare_cases():
    # Exact words preserve NaN sign/payload, zero signs and denormal bits.
    profiles = (
        ((0x3f800000, 0x40000000, 0xc0400000, 0x40800000),
         (0x3f800000, 0x40000000, 0xc0400000, 0x40800000)),
        ((0x40000000, 0x40400000, 0x40800000, 0x40a00000),
         (0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000)),
        ((0xc0000000, 0xc0400000, 0xc0800000, 0xc0a00000),
         (0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000)),
        ((0x3f800000, 0xbf800000, 0, 0x80000000),
         (0x3f800000, 0x3f800000, 0, 0)),
        ((0x007fffff, 0, 0x80000001, 0x80000000),
         (0, 1, 0x80000000, 0x807fffff)),
        ((0x7f800000, 0xff800000, 0x7fc00001, 0xff800001),
         (0x7f800000, 0x7f800000, 0xffc00001, 0xff800000)),
        ((0, 0x00800000, 0x80800000, 0xff800000),
         (0x80000000, 0x007fffff, 0, 0x807fffff)),
        ((0xbf800000, 0x3f800000, 0x7f800003, 0x40000000),
         (0xbf800000, 0xbf800000, 0, 0x7fc00003)),
    )
    states = ((0, 0xA5C39EF1), (1, 0x5A3C61EE), (0x10000, 0x5A3C61EE), (0x10001, 0xA5C39EF1))
    for op, xo in (('vcmpbfp', 966), ('vcmpeqfp', 198), ('vcmpgefp', 454), ('vcmpgtfp', 710)):
        for partition in equality_partitions(3):
            vd, a, b = (_ALIAS_VRS[i] for i in partition)
            alias = ''.join(map(str, partition))
            for profile, (left, right) in enumerate(profiles):
                if a == b:
                    right = left
                images = {reg: bytes((reg * 37 + i * 7) % 256 for i in range(16))
                          for reg in _ALIAS_VRS}
                images[a] = sat_lane_bytes(left, 4, False)
                images[b] = sat_lane_bytes(right, 4, False)
                for vscr, cr in states:
                    words = [fp_compare_word(op, x, y, bool(vscr & 0x10000))
                             for x, y in zip(left, right)]
                    if op == 'vcmpbfp':
                        field = 2 if not any(words) else 0
                    else:
                        field = 8 if all(words) else 0 if any(words) else 2
                    after = dict(images)
                    after[vd] = sat_lane_bytes(words, 4, False)
                    for record in (0, 1):
                        target = vx(vd, a, b, xo + 1024 * record)
                        final_cr = (cr & ~0xf0) | (field << 4) if record else cr
                        suffix = '_record' if record else ''
                        native = op in ('vcmpgefp', 'vcmpgtfp') and not record
                        yield dict(name=f'av_fp_compare_{op}{suffix}_{alias}_{profile}_{vscr:x}',
                                   op=op + ('.' if record else ''), default_bridge=not native,
                                   skip_env='NS_JIT_SKIP_VXO' if native else None,
                                   skip_value=xo if native else None,
                                   **vector_state_case(target, images, after, vscr, cr, vscr, final_cr))


FP_COMPARE_CASES = list(fp_compare_cases())
assert len(FP_COMPARE_CASES) == len({case['hex'] for case in FP_COMPARE_CASES}) == 1280


def fixed_to_fp_word(raw, signed, scale):
    # ALTIVECPEM Rev. 3, pp. 6-49 and 6-50: nearest-even binary32,
    # then an exact binary scale. The smallest nonzero result is 2**-31.
    value = raw - (1 << 32) if signed and raw & 0x80000000 else raw
    if not value:
        return 0
    magnitude = abs(value)
    quantum = 1 << max(0, magnitude.bit_length() - 24)
    integral, remainder = divmod(magnitude, quantum)
    integral += int(2 * remainder > quantum or (2 * remainder == quantum and integral % 2))
    rounded = integral * quantum
    exponent = rounded.bit_length() - 1
    significand = (rounded << 23) >> exponent
    return (int(value < 0) << 31) | ((127 + exponent - scale) << 23) | (significand & 0x7fffff)


def extrema_fp_word(a, b, maximize, nj):
    # ALTIVECPEM Rev. 3, pp. 6-72 and 6-81, sections 3.2.1.2 and
    # 3.2.5. Choose the first NaN and quiet it before ordering values.
    for raw in (a, b):
        if (raw & 0x7fffffff) > 0x7f800000:
            return raw | 0x00400000
    if nj:
        a, b = (raw & 0x80000000 if (raw & 0x7fffffff) < 0x00800000 else raw
                for raw in (a, b))

    def order(raw):
        # Reverse the negative encodings. This places -0 immediately below +0.
        return ~raw if raw & 0x80000000 else raw

    return (max if maximize else min)((a, b), key=order)


def fp_value_images():
    return {reg: bytes((reg * 37 + i * 7) % 256 for i in range(16)) for reg in _ALIAS_VRS}


def fixed_to_fp_cases():
    profiles = (
        (0, 1, 0xffffffff, 0x80000000),
        (0x00ffffff, 0x01000001, 0x01000003, 0xfeffffff),
        (0x7fffffff, 0x80000001, 0xffffff7f, 0xffffff80),
    )
    for op, xo, signed in (('vcfsx', 842, True), ('vcfux', 778, False)):
        vd = _ALIAS_VRS[0]
        for scale in range(32):
            for vb in _ALIAS_VRS[:2]:
                for profile, words in enumerate(profiles):
                    images = fp_value_images()
                    images[vb] = sat_lane_bytes(words, 4, False)
                    after = dict(images)
                    result = [fixed_to_fp_word(raw, signed, scale) for raw in words]
                    after[vd] = sat_lane_bytes(result, 4, False)
                    target = vx(vd, scale, vb, xo)
                    for vscr, cr in ((1, 0xA5C39E71), (0x10000, 0x5A3C618E)):
                        yield dict(name=f'av_fp_values_{op}_{scale}_{vb}_{profile}_{vscr:x}',
                                   op=op, default_bridge=False,
                                   skip_env='NS_JIT_SKIP_VXO', skip_value=xo,
                                   **vector_state_case(target, images, after, vscr, cr, vscr, cr))


def extrema_fp_cases():
    profiles = (
        ((0, 0x80000000, 0, 0x80000000), (0, 0x80000000, 0x80000000, 0)),
        ((1, 0x80000001, 0, 0x80000000), (0x80000000, 0, 0x007fffff, 0x807fffff)),
        ((0x007fffff, 0x807fffff, 0x00800000, 0x80800000),
         (0x00800000, 0x80800000, 0x007fffff, 0x807fffff)),
        ((0x7f800000, 0xff800000, 0xff800000, 0x7f800000),
         (0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000)),
        ((0x7f800015, 0xffc00025, 0x40000000, 0x3f800000),
         (0xffc00035, 0x7f800045, 0xff800055, 0x7fc00065)),
        ((0x40000000, 0xc0000000, 0x7fc00075, 0xff800085),
         (0x3f800000, 0xbf800000, 0xff800095, 0x7f8000a5)),
        ((0x3f800000, 0xbf800000, 0xffc00035, 0x7f800045),
         (0x7f800015, 0xffc00025, 0x40000000, 0x3f800000)),
        ((0x40000000, 0xc0000000, 0, 0xff800000),
         (0x40000000, 0xc0000000, 0, 0xff800000)),
    )
    states = ((0, 0xA5C39E71), (1, 0x5A3C618E), (0x10000, 0xA5C39E71), (0x10001, 0x5A3C618E))
    for op, xo, maximize in (('vmaxfp', 1034, True), ('vminfp', 1098, False)):
        for partition in equality_partitions(3):
            vd, a, b = (_ALIAS_VRS[i] for i in partition)
            alias = ''.join(map(str, partition))
            for profile, (left, right) in enumerate(profiles):
                if a == b:
                    right = left
                images = fp_value_images()
                images[a] = sat_lane_bytes(left, 4, False)
                images[b] = sat_lane_bytes(right, 4, False)
                target = vx(vd, a, b, xo)
                for vscr, cr in states:
                    result = [extrema_fp_word(x, y, maximize, bool(vscr & 0x10000))
                              for x, y in zip(left, right)]
                    after = dict(images)
                    after[vd] = sat_lane_bytes(result, 4, False)
                    yield dict(name=f'av_fp_values_{op}_{alias}_{profile}_{vscr:x}',
                               op=op, default_bridge=False,
                               skip_env='NS_JIT_SKIP_VXO', skip_value=xo,
                               **vector_state_case(target, images, after, vscr, cr, vscr, cr))


FP_VALUES_CASES = list(fixed_to_fp_cases()) + list(extrema_fp_cases())
assert len(FP_VALUES_CASES) == len({case['hex'] for case in FP_VALUES_CASES}) == 1088


def vector_x_form(vreg, ra, rb, xo):
    return (31 << 26) | (vreg << 21) | (ra << 16) | (rb << 11) | (xo << 1)


def alignment_address(mode, offset):
    values = {0: 0xdeadbeef, 26: 0x1234567c, 27: 0x7ffffffe}
    if mode == 'abs':
        values[27] = 0x80001230 + offset
        return 0, 27, values
    if mode == 'add-wrap':
        values[26], values[27] = 0xfffffff8, 8 + offset
        return 26, 27, values
    if mode == 'rb0':
        values[0] = 0x98765430 + ((offset - values[26]) & 15)
        return 26, 0, values
    if mode == 'both-zero':
        values[0] = 0xfffffff0 + offset
        return 0, 0, values
    # With one nonzero register providing both terms, only even offsets exist.
    values[26] = 0xffffff80 + offset // 2
    return 26, 26, values


def vector_alignment_cases():
    # ALTIVECPEM Rev. 3, 6-18 and 6-20. These generate selectors only.
    vd = _ALIAS_VRS[0]
    for op, xo in (('lvsl', 6), ('lvsr', 38)):
        for mode in ('abs', 'add-wrap', 'rb0', 'both-zero', 'same-nonzero'):
            for offset in range(0, 16, 2 if mode == 'same-nonzero' else 1):
                ra, rb, values = alignment_address(mode, offset)
                assert ((values[ra] if ra else 0) + values[rb]) & 15 == offset
                setup = [word for reg, value in values.items()
                         for word in (lis(reg, value >> 16), ori(reg, value & 0xffff))]
                start = offset if op == 'lvsl' else 16 - offset
                images = fp_value_images()
                after = dict(images)
                after[vd] = bytes(range(start, start + 16))
                for vscr, cr in ((1, 0xA5C39E71), (0x10000, 0x5A3C618E)):
                    case = vector_state_case(vector_x_form(vd, ra, rb, xo), images, after,
                                             vscr, cr, vscr, cr, setup=setup)
                    case['expected'].update(values)
                    yield dict(name=f'av_vector_memory_{op}_{mode}_{offset}_{vscr:x}', op=op,
                               default_bridge=False, skip_env='NS_JIT_SKIP_XO',
                               skip_value=xo, **case)


def vector_transfer_cases():
    # ALTIVECPEM Rev. 3, 6-14 to 6-17, 6-21 to 6-22, 6-25 to 6-29.
    # Full and element forms clear low address bits at the transfer width.
    forms = (('lvebx', 7, 1, True), ('lvehx', 39, 2, True), ('lvewx', 71, 4, True),
             ('lvx', 103, 16, True), ('lvxl', 359, 16, True),
             ('stvebx', 135, 1, False), ('stvehx', 167, 2, False), ('stvewx', 199, 4, False),
             ('stvx', 231, 16, False), ('stvxl', 487, 16, False))
    vreg = _ALIAS_VRS[0]
    mem_base, guard = 0x840, 8
    memory_registers = range(23, 31)
    for op, xo, width, is_load in forms:
        for offset in range(16):
            first = offset & ~(width - 1)
            for ra in (0, 1):
                for profile, (vscr, cr) in enumerate(((1, 0xA5C39E71), (0x10000, 0x5A3C618E))):
                    mem = bytes((0x9d + i * 37 + profile * 73) % 256 for i in range(32))
                    expected_mem = bytearray(mem)
                    images = fp_value_images()
                    source = bytes(range(16 * profile, 16 * (profile + 1)))
                    if not is_load:
                        images[vreg] = source
                    after = dict(images)
                    if is_load and width == 16:
                        after[vreg] = mem[guard:guard + 16]
                    elif not is_load:
                        expected_mem[guard + first:guard + first + width] = source[first:first + width]
                    setup = []
                    for i, value in enumerate(merge_unpack_words(mem[:16]) + merge_unpack_words(mem[16:])):
                        setup += [lis(3, value >> 16), ori(3, value & 0xffff),
                                  stw(3, mem_base - guard + i * 4, 1)]
                    if not is_load:
                        # The store source is generated by the selector instruction,
                        # so a pair of matching load/store byte-order bugs cannot hide.
                        setup += [li(0, 0), (lvsr if profile else lvsl)(vreg, 0, 0)]
                    setup += [lis(0, 0xdead), ori(0, 0xbeef),
                              li(4, mem_base + offset) if ra else addi(4, 1, mem_base + offset)]
                    readback = [lwz(gpr, mem_base - guard + 4 * i, 1)
                                for i, gpr in enumerate(memory_registers)]
                    target = vector_x_form(vreg, ra, 4, xo)
                    case = vector_state_case(target, images, after, vscr, cr, vscr, cr,
                                             setup=setup, extra_readback=readback)
                    expected = case['expected']
                    expected[0] = 0xdeadbeef
                    for i, gpr in enumerate(memory_registers):
                        expected[gpr] = int.from_bytes(expected_mem[i * 4:i * 4 + 4], 'big')
                    masks = {}
                    if is_load and width < 16:
                        # Only the specified element is defined by the ISA.
                        gpr = 6 + first // 4
                        shift = 8 * (4 - first % 4 - width)
                        masks[gpr] = ((1 << (8 * width)) - 1) << shift
                        for other in range(6, 10):
                            del expected[other]
                        expected[gpr] = int.from_bytes(mem[guard + first:guard + first + width], 'big') << shift
                    else:
                        gpr = 6 if is_load else memory_registers[(guard + first) // 4]
                    yield dict(name=f'av_vector_memory_{op}_{ra}_{offset}_{profile}', op=op,
                               default_bridge=False, skip_env='NS_JIT_SKIP_XO',
                               skip_value=xo, masks=masks, corrupt_reg=gpr, **case)


VECTOR_MEMORY_CASES = list(vector_alignment_cases()) + list(vector_transfer_cases())
assert len(VECTOR_MEMORY_CASES) == len({case['hex'] for case in VECTOR_MEMORY_CASES}) == 928


_VSCR_STATES = (0, 1, 0x10000, 0x10001)
_VSCR_RESERVED_PATTERNS = (0, 0x7ffe0000, 0x0000a5a4, 0xfffefffe)


def vscr_seed_images():
    return {reg: bytes((reg * 61 + i * 17) % 256 for i in range(16)) for reg in _ALIAS_VRS}


def vscr_transfer_cases():
    # ALTIVECPEM Rev. 3 Table 2-1. Reserved bits written as ones read
    # either way, but reserved bits written as zeros must read zero.
    for index, reg in enumerate(_ALIAS_VRS):
        for requested in _VSCR_STATES:
            for reserved in _VSCR_RESERVED_PATTERNS:
                raw = requested | reserved
                mask = 0xffffffff ^ reserved
                cr = 0xA5C39E71 if requested & 1 else 0x5A3C618E
                images = vscr_seed_images()
                after = dict(images)
                after[reg] = sat_lane_bytes((0, 0, 0, requested), 4, False)
                case = vector_state_case(mfvscr(reg), images, after, raw, cr, requested, cr)
                word = 9 + 4 * index
                yield dict(name=f'av_vector_control_mfvscr_{reg}_{raw:08x}', op='mfvscr',
                           default_bridge=True, masks={5: mask, word: mask}, corrupt_reg=word, **case)
        for old in _VSCR_STATES:
            for requested in _VSCR_STATES:
                for reserved in _VSCR_RESERVED_PATTERNS:
                    raw = requested | reserved
                    cr = 0x5A3C618E if old & 1 else 0xA5C39E71
                    images = vscr_seed_images()
                    # Distinct upper words expose decoding the wrong source word.
                    images[reg] = sat_lane_bytes((0xfffefffe, 0xdcba9876, 0xffffffff ^ raw, raw), 4, False)
                    yield dict(name=f'av_vector_control_mtvscr_{reg}_{old:x}_{raw:08x}', op='mtvscr',
                               default_bridge=True, masks={5: 0xffffffff ^ reserved}, corrupt_reg=5,
                               **vector_state_case(mtvscr(reg), images, images, old, cr, requested, cr))


def vscr_order_cases():
    # pp. 2-6, 6-23 and 6-24. Score values on both sides of the same move.
    for old in _VSCR_STATES:
        new = old ^ 0x10001
        images = vscr_seed_images()
        images[3] = sat_lane_bytes((1, 0x80000001, 0x007fffff, 0x807fffff), 4, False)
        images[6] = sat_lane_bytes((0, 0x80000000, 0, 0x80000000), 4, False)
        after = dict(images)
        for dest, state in ((1, old), (2, new)):
            after[dest] = images[6 if state & 0x10000 else 3]
        source = sat_lane_bytes((0xa5a55a5a, 0xffffffff, 0x87654321, new), 4, False)
        setup = load_bytes(4, list(source)) + [vx(1, 3, 6, 10)]
        cr = 0xA5C39E71
        yield dict(name=f'av_vector_control_mtvscr_context_{old:x}', op='mtvscr', default_bridge=True,
                   **vector_state_case(mtvscr(4), images, after, old, cr, new, cr,
                                       setup=setup, following=(vx(2, 3, 6, 10),)))

        images = vscr_seed_images()
        images[3] = sat_lane_bytes((0xffffffff, 12, 0xffffffff, 0), 4, False)
        images[6] = sat_lane_bytes((1, 5, 0, 4), 4, False)
        sat_add = vx(2, 3, 6, 640)
        for saturates_before in (False, True):
            after = dict(images)
            after[2] = sat_lane_bytes((0xffffffff, 17, 0xffffffff, 4), 4, False)
            after[1] = sat_lane_bytes((0, 0, 0, old | int(saturates_before)), 4, False)
            cr = 0x5A3C618E
            yield dict(name=f'av_vector_control_mfvscr_precise_{old:x}_{int(saturates_before)}',
                       op='mfvscr', default_bridge=True, corrupt_reg=9,
                       **vector_state_case(mfvscr(1), images, after, old, cr, old | 1, cr,
                                           setup=(sat_add,) if saturates_before else (),
                                           following=() if saturates_before else (sat_add,)))


def vector_hint_cases():
    # ALTIVECPEM Rev. 3, 6-9 to 6-13. Only scalar-visible effects are
    # scored, including one valid stream block and untouched registers.
    for op, xo, high in (('dst', 342, 0), ('dstt', 342, 16),
                         ('dstst', 374, 0), ('dststt', 374, 16),
                         ('dss', 822, 0), ('dssall', 822, 16)):
        for stream in range(4):
            ra, rb = (0, 0) if xo == 822 else (26, 27)
            target = vector_x_form(high | stream, ra, rb, xo)
            values = (0x12345678, 0x90abcdef, 0xfedcba98, 0x76543210)
            setup = [addi(26, 1, 0x840), lis(27, 0x0101), ori(27, 0x0010)]
            for i, word in enumerate(values):
                setup += [lis(3, word >> 16), ori(3, word & 0xffff), stw(3, 0x840 + 4 * i, 1)]
            readback = [lwz(reg, 0x840 + i * 4, 1) for i, reg in enumerate(range(28, 32))]
            images = {reg: bytes((reg * 53 + i * 7) % 256 for i in range(16)) for reg in _ALIAS_VRS}
            for vscr, cr in ((1, 0xA5C39E71), (0x10000, 0x5A3C618E)):
                case = vector_state_case(target, images, images, vscr, cr, vscr, cr,
                                         setup=setup, extra_readback=readback)
                case['expected'].update(dict(zip(range(28, 32), values)))
                case['expected'].update({26: 0x10ffc840, 27: 0x01010010})
                yield dict(name=f'av_vector_control_{op}_{stream}_{vscr:x}', op=op,
                           default_bridge=False, skip_env='NS_JIT_SKIP_XO',
                           skip_value=xo, corrupt_reg=28, **case)


def vrsave_x_form(reg, write=False):
    # SPR 256 has its two five-bit encoding halves in reversed order.
    return vector_x_form(reg, 0, 256 >> 5, 467 if write else 339)


def vrsave_cases():
    # ALTIVECPEM Rev. 3, 2.3.3. VRSAVE is a user-level 32-bit SPR.
    for op in ('mfvrsave', 'mtvrsave'):
        write = op == 'mtvrsave'
        for msr in (0, 0x4000, 0x02000000, 0x02004000):
            for value in (0, 1, 0x80000000, 0xffffffff, 0xa55a3cc3):
                prior = value ^ 0xffffffff
                cr = 0xA5C39E71 if value & 1 else 0x5A3C618E
                target = vrsave_x_form(26, True) if write else vrsave_x_form(23)
                seed = prior if write else value
                words = [lis(25, seed >> 16), ori(25, seed & 0xffff), vrsave_x_form(25, True),
                         lis(26, value >> 16), ori(26, value & 0xffff),
                         lis(3, cr >> 16), ori(3, cr & 0xffff), mtcrf_all(3),
                         branch_rel(8), 0x60000000]
                pc = 0x10004000 + 4 * len(words)
                words += [target, mfcr(22)]
                expected = {22: cr, 23: value, 25: seed, 26: value}
                if write:
                    words.append(vrsave_x_form(23))
                else:
                    words += [lis(24, prior >> 16), ori(24, prior & 0xffff),
                              vrsave_x_form(24, True), vrsave_x_form(27)]
                    expected[27] = prior
                yield dict(name=f'av_vector_control_{op}_{msr:x}_{value:08x}', op=op,
                           msr=f'0x{msr:x}', target=target, target_pc=pc, default_bridge=False,
                           skip_env='NS_JIT_SKIP_SPR', skip_value=256, corrupt_reg=23,
                           hex=' '.join(map(H, words)), expected=expected)


VECTOR_CONTROL_CASES = [*vscr_transfer_cases(), *vscr_order_cases(), *vector_hint_cases(), *vrsave_cases()]
assert len(VECTOR_CONTROL_CASES) == len({(c.get('msr'), c['hex']) for c in VECTOR_CONTROL_CASES}) == 420


def fp_estimate_value(raw):
    # Binary64 represents every finite binary32 value exactly.
    return Decimal.from_float(struct.unpack('>f', raw.to_bytes(4, 'big'))[0])


def estimate_interval(reference, error):
    return str(reference - error), str(reference + error)


def vector_estimate_result(op, raw, nj, log_two):
    inf, sign_bit, quiet_nan = 0x7f800000, 0x80000000, 0x7fc00000
    magnitude, sign = raw & 0x7fffffff, raw & sign_bit
    if magnitude > inf:
        return raw | 0x00400000
    if nj and magnitude < 0x00800000:
        raw, magnitude = sign, 0

    if op == 'vrefp':
        if not magnitude:
            return sign | inf
        if magnitude == inf:
            return sign
        reference = 1 / fp_estimate_value(raw)
        if nj and abs(reference) < Decimal(2) ** -126:
            return sign
        return estimate_interval(reference, abs(reference) / 4096)

    if op == 'vrsqrtefp':
        if not magnitude:
            return sign | inf
        if sign:
            return quiet_nan
        if magnitude == inf:
            return 0
        reference = 1 / fp_estimate_value(raw).sqrt()
        return estimate_interval(reference, reference / 4096)

    if op == 'vlogefp':
        if not magnitude:
            return sign_bit | inf
        if sign:
            return quiet_nan
        if magnitude == inf:
            return inf
        x = fp_estimate_value(raw)
        reference = x.ln() / log_two
        error = Decimal(1) / 32
        if abs(x - 1) > Decimal(1) / 8:
            error = min(error, abs(reference) / 8)
        return estimate_interval(reference, error)

    assert op == 'vexptefp'
    if magnitude == inf:
        return 0 if sign else inf
    x = fp_estimate_value(raw)
    if x == x.to_integral_value():
        exponent = int(x)
        # The selected integer exponents give representable powers of two.
        assert -149 <= exponent <= 127
        if exponent < -126:
            return 0 if nj else 1 << (exponent + 149)
        return (exponent + 127) << 23
    reference = (x * log_two).exp()
    return estimate_interval(reference, reference / 16)


def vector_estimate_cases():
    # ALTIVECPEM Rev. 3, 6-67, 6-69, 6-123 and 6-132. Check estimate
    # error envelopes independently of the emulator and host libm outputs.
    common = (
        (0, 0x80000000, 0x7f800000, 0xff800000),
        (0x7fc00111, 0xffc00222, 0x7f800333, 0xff800444),
        (0x3f000000, 0x3f800000, 0x40000000, 0x40400000),
        (0xbf000000, 0xbf800000, 0xc0000000, 0xc0400000),
        (0x007fffff, 0x807fffff, 0x00800000, 0x80800000),
    )
    reciprocal = (
        (0x7f000000, 0xff000000, 0x7f7fffff, 0xff7fffff),
        (0x3f800001, 0x40200000, 0x41200000, 0x42280000),
    )
    logarithm = (
        (0x3f700000, 0x3f7fffff, 0x3f800001, 0x3f880000),
        (0x42c80000, 0x4b000001, 0x7f7fffff, 0xff7fffff),
    )
    exponential = (
        (0xc3150000, 0xc2fe0000, 0xc2fc0000, 0x42fe0000),
        (0xc3140000, 0xbf400000, 0x3f400000, 0x42fc0000),
    )
    forms = (('vrefp', 266, reciprocal), ('vrsqrtefp', 330, reciprocal),
             ('vlogefp', 458, logarithm), ('vexptefp', 394, exponential))
    states = ((0, 0xA5C39E71), (1, 0x5A3C618E), (0x10000, 0xA5C39E71), (0x10001, 0x5A3C618E))
    vd = _ALIAS_VRS[0]
    with localcontext() as context:
        context.prec = 80
        log_two = Decimal(2).ln()
        for op, xo, extra in forms:
            for profile, words in enumerate(common + extra):
                for vb in _ALIAS_VRS[:2]:
                    images = fp_value_images()
                    images[vb] = sat_lane_bytes(words, 4, False)
                    after = dict(images)
                    after[vd] = bytes(16)
                    for vscr, cr in states:
                        target = vx(vd, 0, vb, xo)
                        case = vector_state_case(target, images, after, vscr, cr, vscr, cr)
                        bounds = {}
                        for gpr, word in enumerate(words, 6):
                            value = vector_estimate_result(op, word, bool(vscr & 0x10000), log_two)
                            if isinstance(value, int):
                                case['expected'][gpr] = value
                            else:
                                del case['expected'][gpr]
                                bounds[gpr] = value
                        native = op == 'vrsqrtefp'
                        yield dict(name=f'av_fp_estimate_{op}_{profile}_{vb}_{vscr:x}',
                                   op=op, default_bridge=not native, bounds=bounds,
                                   skip_env='NS_JIT_SKIP_VXO' if native else None,
                                   skip_value=xo if native else None, **case)


FP_ESTIMATE_CASES = list(vector_estimate_cases())
assert len(FP_ESTIMATE_CASES) == len({c['hex'] for c in FP_ESTIMATE_CASES}) == 224


def saturated_pack_state_cases():
    for op, xo, bits, source_signed, dest_signed in _PACK_ALIAS_FORMS:
        out_bits = bits // 2
        low = -(1 << (out_bits - 1)) if dest_signed else 0
        high = (1 << (out_bits - int(dest_signed))) - 1
        lanes = 128 // bits
        profiles = [('edge', high), ('above', high + 1)]
        if source_signed:
            profiles.append(('below', low - 1))
        for partition in equality_partitions(3):
            vd, va, vb = (_ALIAS_VRS[index] for index in partition)
            for profile, last in profiles:
                a = [low, low + 1] + list(range(2, lanes))
                b = list(range(lanes, 2 * lanes - 2)) + [high - 1, last]
                if va == vb:
                    a[-2:] = b[-2:]
                    b = a
                images = dict.fromkeys(_ALIAS_VRS, bytes([0xA5] * 16))
                images[va] = bytes(pack_alias_bytes(a, bits))
                images[vb] = bytes(pack_alias_bytes(b, bits))
                saturated, *packed = pack_alias_oracle(
                    a, b, bits, source_signed, dest_signed, 0)
                after = dict(images)
                after[vd] = b''.join(word.to_bytes(4, 'big') for word in packed)
                yield from sat_binary_state_cases(
                    'pack', op, xo, partition, profile, images, after, saturated,
                    default_bridge=op not in ('vpkshus', 'vpkswss'))


SAT_PACK_CASES = list(saturated_pack_state_cases())
assert len(SAT_PACK_CASES) == len({case['hex'] for case in SAT_PACK_CASES}) == 320


# AltiVec PEM 3.2 and Chapter 6 describe a single binary32 rounding after the
# exact arithmetic. Use rational operands so the oracle cannot inherit host
# intermediate rounding, contraction, or signed-zero behavior.
_FP_ARITH_SIGN = 0x80000000
_FP_ARITH_INF = 0x7f800000
_FP_ARITH_NAN = 0x7fc00000


def fp_arith_magnitude(bits, nj):
    magnitude = bits & 0x7fffffff
    if magnitude == _FP_ARITH_INF:
        return None
    if nj and magnitude < 0x00800000:
        return Fraction(0)
    exponent = magnitude >> 23
    significand = (magnitude & 0x7fffff) + ((1 << 23) if exponent else 0)
    return Fraction(significand) * Fraction(2) ** ((exponent or 1) - 150)


def fp_arith_round(magnitude, sign):
    if not magnitude:
        return sign
    exponent = magnitude.numerator.bit_length() - magnitude.denominator.bit_length()
    if magnitude < Fraction(2) ** exponent:
        exponent -= 1
    shift = max(exponent - 23, -149)
    rounded = round(magnitude / Fraction(2) ** shift)
    if rounded < 1 << 23:
        assert shift == -149
        return sign | rounded
    if rounded == 1 << 24:
        rounded >>= 1
        shift += 1
    exponent = shift + 23
    if exponent > 127:
        return sign | _FP_ARITH_INF
    return sign | ((exponent + 127) << 23) | (rounded & 0x7fffff)


def fp_arith_add(a_sign, a, b_sign, b):
    if a is None and b is None and a_sign != b_sign:
        return _FP_ARITH_NAN
    if a is None:
        return a_sign | _FP_ARITH_INF
    if b is None:
        return b_sign | _FP_ARITH_INF
    total = (-a if a_sign else a) + (-b if b_sign else b)
    negative = total < 0 or (not total and a_sign and b_sign)
    return fp_arith_round(abs(total), _FP_ARITH_SIGN if negative else 0)


def fp_arith_word(op, a, b, c, nj):
    operands = (a, b) if c is None else (a, b, c)
    for word in operands:
        if (word & 0x7fffffff) > _FP_ARITH_INF:
            return word | 0x00400000
    a_mag, b_mag = (fp_arith_magnitude(bits, nj) for bits in (a, b))
    a_sign, b_sign = a & _FP_ARITH_SIGN, b & _FP_ARITH_SIGN
    if c is not None:
        c_mag = fp_arith_magnitude(c, nj)
        if (a_mag is None and c_mag == 0) or (c_mag is None and a_mag == 0):
            return _FP_ARITH_NAN
        a_mag = None if a_mag is None or c_mag is None else a_mag * c_mag
        a_sign ^= c & _FP_ARITH_SIGN
    if op in ('vsubfp', 'vnmsubfp'):
        b_sign ^= _FP_ARITH_SIGN
    result = fp_arith_add(a_sign, a_mag, b_sign, b_mag)
    if op == 'vnmsubfp' and result != _FP_ARITH_NAN:
        result ^= _FP_ARITH_SIGN
    if nj and (result & 0x7fffffff) < 0x00800000:
        result &= _FP_ARITH_SIGN
    return result


assert fp_arith_word('vmaddfp', 0x3f800001, 0xbf800000, 0x3f7ffffe, False) == 0xa8800000
assert fp_arith_word('vnmsubfp', 0x3f800001, 0x3f800000, 0x3f7ffffe, False) == 0x28800000
assert fp_arith_word('vnmsubfp', 0x3f800000, 0x3f800000, 0x3f800000, False) == 0x80000000
assert fp_arith_word('vaddfp', 0x7f800000, 0xff800000, None, False) == _FP_ARITH_NAN
assert fp_arith_word('vaddfp', 0x00800000, 0x807fffff, None, False) == 1


_FP_ARITH_PROFILES = (
    ((0x3f800001,0x3f800001,0x3f800000,0x40000000),
     (0xbf800000,0x3f800000,0x3f800000,0x40000000),
     (0x3f7ffffe,0x3f7ffffe,0x3f800000,0x3f800000)),
    ((0x7f7fffff,0xff7fffff,0x7f7fffff,0x00800000),
     (0xff7fffff,0x7f7fffff,0x7f7fffff,0),
     (0x40000000,0x40000000,0x40000000,0x3f000000)),
    ((0,0x80000000,0,0x80000000), (0x80000000,0,0,0x80000000),
     (0x3f800000,0x3f800000,0xbf800000,0xbf800000)),
    ((0x00800000,0x80800000,1,0x80000001), (0x807fffff,0x007fffff,0x00800000,0x80800000),
     (0x3f800000,0x3f800000,0x3f800000,0x3f800000)),
    ((0x7f800000,0xff800000,0x7f800000,0x40000000), (0xff800000,0x7f800000,0x7f800000,0),
     (0x3f800000,0x3f800000,0,0x7f800000)),
    ((0x7f800001,0xffc00011,0x40000000,0x3f800000), (0xffc00022,0x7f800033,0xff800044,0x40000000),
     (0x7fc00055,0xff800066,0x7fc00077,0xff800088)),
    ((0x33800000,0x33800000,0xb3800000,0xb3800000), (0x3f800000,0x3f800001,0xbf800000,0xbf800001),
     (0x3f800000,0x3f800000,0x3f800000,0x3f800000)),
    ((0x40400000,0xc0400000,0x00800000,0x80800000), (0x40400000,0xc0400000,0,0x80000000),
     (0x3f800000,0x3f800000,0x3f000000,0x3f000000)),
)


def fp_arithmetic_cases():
    forms = (('vaddfp', 10, False), ('vsubfp', 74, False),
             ('vmaddfp', 46, True), ('vnmsubfp', 47, True))
    states = ((0, 0xa5c39e71), (1, 0x5a3c618e),
              (0x10000, 0xa5c39e71), (0x10001, 0x5a3c618e))
    for op, xo, fused in forms:
        for partition in equality_partitions(4 if fused else 3):
            vd, *sources = (_ALIAS_VRS[index] for index in partition)
            alias = ''.join(map(str, partition))
            encode = va if fused else vx
            target = encode(vd, *sources, xo)
            for profile, operands in enumerate(_FP_ARITH_PROFILES):
                values = {}
                for reg, lanes in zip(sources, operands):
                    values.setdefault(reg, lanes)
                images = {reg: bytes((reg * 37 + i * 7) % 256 for i in range(16))
                          for reg in _ALIAS_VRS}
                for reg, lanes in values.items():
                    images[reg] = sat_lane_bytes(lanes, 4, False)
                selected = [values[reg] for reg in sources]
                if not fused:
                    selected.append((None,) * 4)
                for vscr, cr in states:
                    result = [fp_arith_word(op, a, b, c, bool(vscr & 0x10000))
                              for a, b, c in zip(*selected)]
                    after = dict(images)
                    after[vd] = sat_lane_bytes(result, 4, False)
                    yield dict(name=f'{op}-{alias}-{profile}-{vscr:x}',
                               op=op, default_bridge=False,
                               skip_env='NS_JIT_SKIP_VAO' if fused else 'NS_JIT_SKIP_VXO',
                               skip_value=xo,
                               **vector_state_case(target, images, after,
                                                   vscr, cr, vscr, cr))


FP_ARITH_CASES = list(fp_arithmetic_cases())
assert len(FP_ARITH_CASES) == len({case['hex'] for case in FP_ARITH_CASES}) == 1280


# Rev. 3 pp. 6-125 to 6-128. Decode the exact binary32 significand;
# a host-directed rounding mode would compromise this independent oracle.
def fp_round_word(op, bits, nj):
    sign = bits & 0x80000000
    exponent = (bits >> 23) & 0xff
    fraction = bits & 0x7fffff
    if exponent == 0xff:
        return bits | 0x00400000 if fraction else bits
    if not exponent and nj and op in ('vrfim', 'vrfip'):
        return sign
    if exponent >= 150:
        return bits

    significand = ((1 << 23) | fraction) if exponent else fraction
    unit = 1 << (150 - (exponent or 1))
    integer, remainder = divmod(significand, unit)
    if op == 'vrfin':
        tie_odd = 2 * remainder == unit and integer & 1
        integer += int(2 * remainder > unit or tie_odd)
    if (op == 'vrfim' and sign) or (op == 'vrfip' and not sign):
        integer += int(remainder != 0)
    if not integer:
        return sign
    exponent = integer.bit_length() - 1
    return sign | ((127 + exponent) << 23) | ((integer << (23 - exponent)) & 0x7fffff)


assert fp_round_word('vrfin', 0x3fc00000, False) == 0x40000000
assert fp_round_word('vrfin', 0xbf000000, False) == 0x80000000
assert fp_round_word('vrfin', 0x7f800001, True) == 0x7fc00001
assert fp_round_word('vrfip', 1, False) == 0x3f800000
assert fp_round_word('vrfip', 1, True) == 0
assert fp_round_word('vrfim', 0x80000001, False) == 0xbf800000


_FP_ROUND_PROFILES = (
    (0x3f000000, 0xbf000000, 0x3fc00000, 0xbfc00000),
    (0x40200000, 0xc0200000, 0x40600000, 0xc0600000),
    (0x3effffff, 0x3f000001, 0xbeffffff, 0xbf000001),
    (0x00000001, 0x80000001, 0x007fffff, 0x807fffff),
    (0x4affffff, 0xcaffffff, 0x4b000000, 0xcb800001),
    (0x00000000, 0x80000000, 0x7f800000, 0xff800000),
    (0x7f800001, 0xffa54321, 0x7fc00009, 0xffc00001),
    (0x00800000, 0x80800000, 0x7f7fffff, 0xff7fffff),
)


def fp_round_cases():
    forms = (('vrfim', 714), ('vrfin', 522), ('vrfip', 650), ('vrfiz', 586))
    states = ((0, 0xa5c39e71), (1, 0x5a3c618e),
              (0x10000, 0xa5c39e71), (0x10001, 0x5a3c618e))
    vd = _ALIAS_VRS[0]
    for op, xo in forms:
        for profile, words in enumerate(_FP_ROUND_PROFILES):
            for vb in _ALIAS_VRS[:2]:
                images = {reg: bytes((reg * 37 + i * 7) % 256 for i in range(16))
                          for reg in _ALIAS_VRS}
                images[vb] = sat_lane_bytes(words, 4, False)
                target = vx(vd, 0, vb, xo)
                for vscr, cr in states:
                    result = [fp_round_word(op, word, bool(vscr & 0x10000))
                              for word in words]
                    after = dict(images)
                    after[vd] = sat_lane_bytes(result, 4, False)
                    yield dict(name=f'{op}-{profile}-{vb}-{vscr:x}', op=op,
                               default_bridge=op in ('vrfim', 'vrfip'),
                               skip_env='NS_JIT_SKIP_VXO', skip_value=xo,
                               **vector_state_case(target, images, after,
                                                   vscr, cr, vscr, cr))


FP_ROUND_CASES = list(fp_round_cases())
assert len(FP_ROUND_CASES) == len({case['hex'] for case in FP_ROUND_CASES}) == 256


def to_fixed_word(bits, signed, scale):
    exponent = (bits >> 23) & 255
    fraction = bits & ((1 << 23) - 1)
    negative = bool(bits >> 31)
    lo, hi = (-(1 << 31), (1 << 31) - 1) if signed else (0, (1 << 32) - 1)
    if exponent == 255:
        if fraction:
            return 0, False
        return (lo if negative else hi) & 0xffffffff, True
    significand = (1 << 23) | fraction if exponent else fraction
    power = (exponent or 1) - 150 + scale
    # Shift the unsigned magnitude so fractional negatives truncate toward zero.
    magnitude = significand << power if power >= 0 else significand >> -power
    value = -magnitude if negative else magnitude
    return min(max(value, lo), hi) & 0xffffffff, not lo <= value <= hi


def vector_to_fixed_cases():
    profiles = (
        ('large-positive', 1, (0x5e800000, 0, 0x3fc00000, 0x40000000)),
        ('large-negative', 1, (0xde800001, 0, 0x3fc00000, 0x40000000)),
        ('largest-finite', 31, (0x7f7fffff, 0, 0x3e800000, 0)),
        ('safe-host-cast', 1, (0x5e7fffff, 0, 0x3fc00000, 0x40000000)),
        ('ordinary', 0, (0x3fc00000, 0x3f000000, 0, 0x80000000)),
        ('signed-lower-end', 0, (0xcf000000, 0, 0, 0)),
        ('nan', 31, (0x7fc00001, 0xff800001, 0xffc00003, 0x7f800003)),
        ('infinite', 31, (0xff800000, 0, 0x7f800000, 0)),
        ('negative-fraction', 0, (0xbf000000, 0xbf7fffff, 0, 0)),
        ('negative-integer', 1, (0xbf000000, 0xbf7fffff, 0, 0)),
        ('signed-upper-in-range', 0, (0x4effffff, 0, 0, 0)),
        ('signed-upper-past', 0, (0x4f000000, 0, 0, 0)),
        ('unsigned-upper-in-range', 0, (0x4f7fffff, 0, 0, 0)),
        ('unsigned-upper-past', 0, (0x4f800000, 0, 0, 0)),
    )
    states = ((0, 0xA5C39E71), (1, 0x5A3C618E), (0x10000, 0xA5C39E71), (0x10001, 0x5A3C618E))
    plans = [(name, scale, words, state, cr)
             for name, scale, words in profiles for state, cr in states]
    for scale in range(32):
        state, cr = states[scale % len(states)]
        plans.append(('scale', scale, (0x3f400000, 0xbfc00000, 1, 0x807fffff), state, cr))
    for op, xo, signed in (('vctsxs', 970, True), ('vctuxs', 906, False)):
        vd = _ALIAS_VRS[0]
        for vb in _ALIAS_VRS[:2]:
            for profile, scale, words, vscr, cr in plans:
                values, saturated = zip(*(to_fixed_word(word, signed, scale) for word in words))
                images = {reg: bytes((reg * 37 + i * 7) % 256 for i in range(16))
                          for reg in _ALIAS_VRS}
                images[vb] = b''.join(n.to_bytes(4, 'big') for n in words)
                after = dict(images)
                after[vd] = b''.join(n.to_bytes(4, 'big') for n in values)
                yield dict(name=f'av_to_fixed_{op}_{profile}_{scale}_{vb}_{vscr:x}', op=op,
                           default_bridge=False, skip_env='NS_JIT_SKIP_VXO', skip_value=xo,
                           **vector_state_case(vx(vd, scale, vb, xo), images, after,
                                               vscr, cr, vscr | any(saturated), cr))


TO_FIXED_CASES = list(vector_to_fixed_cases())
assert len(TO_FIXED_CASES) == len({case['hex'] for case in TO_FIXED_CASES}) == 352


if __name__ == "__main__":
    import sys
    if sys.argv[1:] == ["--pixel-modulo-only"]:
        emit_pixel_modulo_block()
        raise SystemExit(0)
    if sys.argv[1:] == ["--permute-shift-only"]:
        emit_permute_shift_block()
        raise SystemExit(0)
    if sys.argv[1:] == ["--merge-unpack-only"]:
        emit_merge_unpack_block()
        raise SystemExit(0)
    if sys.argv[1:] == ["--pack-alias-only"]:
        emit_pack_alias_block()
        raise SystemExit(0)
    print("# ==== AltiVec coverage (generated by gen-altivec-vectors.py) =================")
    for n,h,c in PASS:
        print("# %s"%c); print('T_%s="%s"'%(n,h)); print("TEST_ORDER+=(%s)"%n)
    print("# Literal #1804 XO394/XO458 VSCR[NJ] oracles; all four result lanes are captured.")
    print("vscr_nj_explog_oracle_expected() {")
    print("    case \"$1\" in")
    print("        av_vscr_nj_vexptefp_special_nj0) echo \"00000000 40000000 7FC00000 7F800000 00000000\" ;;")
    print("        av_vscr_nj_vexptefp_special_nj1) echo \"00010000 40000000 7FC00000 7F800000 00000000\" ;;")
    print("        av_vscr_nj_vexptefp_flush_nj0) echo \"00000000 00000001 3F800000 3F800000 7F800000\" ;;")
    print("        av_vscr_nj_vexptefp_flush_nj1) echo \"00010000 00000000 3F800000 3F800000 7F800000\" ;;")
    print("        av_vscr_nj_vexptefp_alias_nj0) echo \"00000000 00000001 3F800000 3F800000 7F800000\" ;;")
    print("        av_vscr_nj_vexptefp_alias_nj1) echo \"00010000 00000000 3F800000 3F800000 7F800000\" ;;")
    print("        av_vscr_nj_vlogefp_special_nj0) echo \"00000000 00000000 7FC00000 7F800000 7FC00000\" ;;")
    print("        av_vscr_nj_vlogefp_special_nj1) echo \"00010000 00000000 7FC00000 7F800000 7FC00000\" ;;")
    print("        av_vscr_nj_vlogefp_flush_nj0) echo \"00000000 C3150000 7FC00000 FF800000 FF800000\" ;;")
    print("        av_vscr_nj_vlogefp_flush_nj1) echo \"00010000 FF800000 FF800000 FF800000 FF800000\" ;;")
    print("        av_vscr_nj_vlogefp_alias_nj0) echo \"00000000 C3150000 7FC00000 FF800000 FF800000\" ;;")
    print("        av_vscr_nj_vlogefp_alias_nj1) echo \"00010000 FF800000 FF800000 FF800000 FF800000\" ;;")
    print("    esac")
    print("}")
    print("# --- repro for the confirmed vspltb/vsplth JIT bug (NOT in TEST_ORDER) ---")
    for n,h,c in BUG:
        print("# BUG %s: %s"%(n,c)); print('# T_%s="%s"'%(n,h))

    emit_pack_alias_oracles()

    emit_merge_unpack_oracles()

    emit_permute_shift_oracles()

    emit_pixel_modulo_block()
