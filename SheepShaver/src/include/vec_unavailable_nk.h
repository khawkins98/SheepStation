/*
 *  vec_unavailable_nk.h - #1286 prototype: MSR[VEC] as an architectural enable,
 *  with AltiVec Unavailable (vector 0xF20) delivered to the NanoKernel's own
 *  handler through the vector table SPRG3 selects; and its FP twin (#2053),
 *  MSR[FP] with FP Unavailable (0x800) delivered the same way.
 *
 *  Pure module: stdint + getenv only, no emulator globals, so the unit test and
 *  both engines share one definition of the opcode set and the delivery plan.
 *
 *  DEFAULT ON since the #1286 flip (PR #2079), outside the opcode harness.
 *  NS_VEC_GATE / NS_FP_GATE = 0/off/false/no (any case) opts out, and the
 *  opt-outs are coupled (either turns both off) unless NS_LAZY_GATE_SPLIT=1;
 *  see ENV POLICY below.  An unrecognised NK handler disarms its unit for the
 *  process (DISARM below).  Opted out, no decode entry is wrapped and no
 *  emitter refuses anything, so behaviour is byte-identical to the pre-gate
 *  emulator.
 *
 *  WHY (technical). The NanoKernel switches vector context lazily. Its VR save
 *  (ROM 0x50323c90) runs only when the outgoing SRR1 has VEC set; it stores
 *  v0/v1, then `mfvscr v0` (v0 := {0,0,0,VSCR}), stores that at +0x200, and
 *  clears VEC in the saved SRR1 (`rlwinm r11,r11,0,7,5`). It never reloads v0.
 *  The task is expected to take AltiVec Unavailable on its next vector
 *  instruction, and the handler (ROM 0x50314240 -> 0x50314180) sets SRR1[VEC]
 *  and restores every VR plus VSCR through ROM 0x50323a60. Without the gate the
 *  task continues with v0 = the VSCR image, which is the #1937 BlockMove splat.
 *  WHY (plain). The guest saves its vector registers, then trusts the CPU to
 *  stop it before it uses them again. We never stopped it.
 *
 *  THE DELIVERY ROUTE, and why it is not physical 0xF20. On hardware (IP=0) the
 *  CPU vectors to physical 0x00000F20. The NK installs a three-word stub there
 *  (ROM template 0x50300f20: mtsprg1 r1; li r1,0xf20; b 0x180) and a shared
 *  dispatcher at 0x180 (template 0x50300180..0x503001b0) that loads the handler
 *  from [SPRG3 + ((vector >> 6) & 0xfc)] and enters it with
 *      SPRG1 = interrupted r1,  SPRG2 = interrupted LR,
 *      r1    = the vector offset (0xf20),  LR = the handler,  r2 unchanged.
 *  0xF00 and 0xF20 share slot 0x3c; the shared entry (ROM 0x50314240) tells
 *  them apart with `mtlr r1 ... cmpwi r8,0xf20`, so r1 = 0xf20 is load-bearing.
 *  In this engine physical [0,0x4000) is shared with 68k low memory and the
 *  Toolbox trap table overwrites 0xF20 (#1227/#1277), so a raw fetch there runs
 *  data. Every other class this engine delivers to the NK (DEC, EXT, SC,
 *  PROGRAM, DSI, ISI) already enters the handler the SPRG3 table names. This
 *  plan does the same for 0xF20 and additionally reproduces the dispatcher's
 *  full register contract above, which is fixed by those ten ROM words.
 *  LIMIT: this re-proposes LOWMEM-ADDRESSING-GRAVEYARD G8 ("route 0xF20 through
 *  the KDP vector table"). G8's objection is that the guest stub is the front
 *  door; the answer here is that the stub and dispatcher have no other effect
 *  than the contract reproduced, except one: the dispatcher parks r2 in
 *  [SPRG3+0] and reloads it before `blr`. Slot 0 is never dispatched (there is
 *  no vector 0x000), so that transient store is not reproduced. Nothing here
 *  repairs the shared low page; raw physical delivery still needs #1277.
 *
 *  WHAT IS GATED. Every AltiVec instruction except the data-stream hints
 *  dst/dstst/dss (XO 342/374/822), which this module treats as not raising
 *  Vector Unavailable (AltiVec PEM; SUSPECTED, not re-read from the manual in
 *  #1286's prototype pass). mfvrsave/mtvrsave are mfspr/mtspr, not AltiVec
 *  instructions, and are not gated. On the 7400 primary opcode 4 is AltiVec
 *  only; the decode table has no other opcode-4 entry.
 *
 *  THE FP TWIN (#2053), NS_FP_GATE=1, independently switchable. The NK also
 *  switches FPRs lazily: its FP save (ROM 0x50323988) clears SRR1[FP]
 *  (`rlwinm r11,r11,0,19,17`), stores f0..f31 at ctx+0x200, then `mffs f0` and
 *  stores that at ctx+0xe0, so f0 is left holding the FPSCR image. The task is
 *  expected to take FP Unavailable (0x800); FPUnavailInt (ROM 0x50313da0) sets
 *  SRR1[FP] and reloads every FPR and FPSCR through ROM 0x50313e40. The 0x800
 *  stub has the other shape (ROM template 0x50300808: mtsprg1 r1; mflr r1;
 *  mtsprg2 r1; mfsprg3 r1; lwz r1,0x20(r1); mtlr r1; blrl), so the handler is
 *  entered with SPRG1 = interrupted r1, SPRG2 = interrupted LR, r1 = the
 *  handler, LR = 0x824 (the word after blrl). FPUnavailInt reads none of r1/LR
 *  before overwriting them; the plan sets them anyway because that is what the
 *  stub leaves. Gated: every floating-point instruction (primary 48-55, 59,
 *  63, and the opcode-31 indexed FP loads/stores and stfiwx).
 *
 *  WHAT IS NOT CLAIMED. A resolved plan is not evidence that the handler ran,
 *  restored anything, or returned. Unresolved plans leave the instruction to
 *  execute permissively (today's behaviour) and are counted, never silent.
 */
#ifndef NS_VEC_UNAVAILABLE_NK_H
#define NS_VEC_UNAVAILABLE_NK_H

#include <stdint.h>
#include <stdlib.h>
#include <strings.h>
#include <stdlib.h>
#include <string.h>
#include "exc_core.h"
#include "ppc_encode.h"   /* handler prefixes assembled from mnemonics */

namespace ns_vec_gate {

static const uint32_t kMsrVec = 0x02000000u;
static const uint32_t kVectorOffset = 0x00000f20u;
/* The dispatcher's `rlwinm r2,r2,26,24,29` on 0xf20: (0xf20 >> 6) & 0xfc. */
static const uint32_t kTableSlotOffset = (kVectorOffset >> 6) & 0xfcu;

static const uint32_t kMsrFp = 0x00002000u;
static const uint32_t kFpVectorOffset = 0x00000800u;
static const uint32_t kFpTableSlotOffset = (kFpVectorOffset >> 6) & 0xfcu;   /* 0x20 */
/* LR the 0x800 stub leaves: the address after its blrl (template 0x50300820). */
static const uint32_t kFpStubReturn = 0x00000824u;

/* True for the instructions that raise FP Unavailable when MSR[FP]=0. */
inline bool is_gated_fp(uint32_t op)
{
	const uint32_t primary = op >> 26;
	if ((primary >= 48u && primary <= 55u) || primary == 59u || primary == 63u)
		return true;
	if (primary != 31u)
		return false;
	switch ((op >> 1) & 0x3ffu) {
	case 535: case 567: case 599: case 631:   /* lfsx lfsux lfdx lfdux */
	case 663: case 695: case 727: case 759:   /* stfsx stfsux stfdx stfdux */
	case 983:                                 /* stfiwx */
		return true;
	default:
		return false;
	}
}

/* True for the instructions that raise AltiVec Unavailable when MSR[VEC]=0. */
inline bool is_gated_altivec(uint32_t op)
{
	const uint32_t primary = op >> 26;
	if (primary == 4u)
		return true;
	if (primary != 31u)
		return false;
	switch ((op >> 1) & 0x3ffu) {
	case 6: case 38:                 /* lvsl lvsr */
	case 7: case 39: case 71:        /* lvebx lvehx lvewx */
	case 103: case 359:              /* lvx lvxl */
	case 135: case 167: case 199:    /* stvebx stvehx stvewx */
	case 231: case 487:              /* stvx stvxl */
		return true;
	default:                         /* includes dst 342, dstst 374, dss 822 */
		return false;
	}
}

/* Handler identities the plan will enter. Each is the first seven words of an
 * NK F20 entry in ROM 9.0.1 (v02.27, decoded SHA-256 0bc7a4a4...59d8), and the
 * relocated copies at 0x00f14240 / 0x00f14bc0 were read word-identical in the
 * i1608a2-Soff1 exit RAM image. Anything else in the slot (the MemRetry and
 * power-idle tables hold 0x00f272e0 there) is refused rather than guessed at:
 * vectoring into a handler whose register contract was not read is how #1227
 * executed data. A different ROM family therefore stays permissive, counted. */
static const unsigned kPrefixWords = 7;
/* ROM 0x50314240: shared F00/F20 entry. mtlr r1; mfsprg0 r1; stw r8,-0x280(r1);
 * stw r13,-0x284(r1); mflr r8; mfcr r13; cmpwi r8,0xf20 (-> 0x50314180). */
static const uint32_t kSharedEntryPrefix[kPrefixWords] = {
	ppc_encode::mtlr(1), ppc_encode::mfsprg(1, 0), ppc_encode::stw(8, -0x280, 1),
	ppc_encode::stw(13, -0x284, 1), ppc_encode::mflr(8), ppc_encode::mfcr(13),
	ppc_encode::cmpwi(0, 8, 0xf20)
};
/* ROM 0x50314bc0: the boot-time availability-probe handler NK init installs in
 * [KDP+0x39c] around the lvewx probe at 0x503113dc. mfsrr1 r1; oris r1,r1,0x200;
 * mtsrr1 r1; mfsprg2 r1; mtlr r1; mfsprg1 r1; rfi. It consumes SPRG1/SPRG2 only. */
static const uint32_t kProbeEntryPrefix[kPrefixWords] = {
	ppc_encode::mfsrr1(1), ppc_encode::oris(1, 1, 0x200), ppc_encode::mtsrr1(1),
	ppc_encode::mfsprg(1, 2), ppc_encode::mtlr(1), ppc_encode::mfsprg(1, 1), ppc_encode::rfi()
};

/* ROM 0x50313da0: FPUnavailInt. mfsprg0 r1; stw r11,-0x290(r1); stw r6,-0x28c(r1);
 * lwz r6,-4(r1); lwz r11,0xe88(r6); addi r11,r11,1; stw r11,0xe88(r6). Read
 * word-identical at relocated 0x00f13da0 in the i1608a2-Soff1 exit image, where
 * the System and Alternate tables hold it in slot 8 (MemRetry/idle: 00f272e0). */
static const uint32_t kFpUnavailPrefix[kPrefixWords] = {
	ppc_encode::mfsprg(1, 0), ppc_encode::stw(11, -0x290, 1), ppc_encode::stw(6, -0x28c, 1),
	ppc_encode::lwz(6, -4, 1), ppc_encode::lwz(11, 0xe88, 6), ppc_encode::addi(11, 11, 1),
	ppc_encode::stw(11, 0xe88, 6)
};

enum class Outcome {
	Resolved,          /* plan filled; caller must apply every field */
	UnsupportedMsr,    /* LE=1 or IP=1: not the NK's SPRG3 route */
	NoTable,           /* SPRG3 is a null/poison sentinel */
	NoHandler,         /* slot unreadable or a sentinel */
	UnknownHandler     /* slot names code that is neither known entry */
};

enum class Handler { None, SharedEntry, ProbeEntry, FpUnavail };
enum class Kind { Vector, Fp };

/* Every register the stub + dispatcher leave different from the interrupted
 * state. The caller applies them all, PC last. */
struct Plan {
	Outcome outcome;
	Handler handler_kind;
	uint32_t table_slot;   /* SPRG3 + 0x3c (F20) or + 0x20 (0x800), for receipts */
	uint32_t handler;
	uint32_t sprg1, sprg2, srr0, srr1, msr, gpr1, lr;
};

/* Reader contract: return false when addr is not readable guest-physical RAM.
 * It must not fault the host and must not have side effects. */
typedef bool (*Read32)(uint32_t addr, uint32_t *out, void *ctx);

inline bool sentinel(uint32_t v)
{
	return v == 0u || v == 0xdeadbeefu || v == 0xffffffffu;
}

inline bool prefix_matches(uint32_t handler, const uint32_t *want,
                           Read32 rd, void *ctx)
{
	for (unsigned i = 0; i < kPrefixWords; ++i) {
		uint32_t w = 0;
		if (!rd(handler + 4u * i, &w, ctx) || w != want[i])
			return false;
	}
	return true;
}

inline Plan prepare(Kind kind, uint32_t pc, uint32_t msr, uint32_t gpr1,
                    uint32_t lr, uint32_t sprg3, Read32 rd, void *ctx)
{
	Plan p;
	memset(&p, 0, sizeof p);
	p.handler_kind = Handler::None;
	/* LE and IP=1 are outside the one route measured here. With IP=1 the CPU
	 * vectors to 0xFFF00xxx (firmware), not to the NK's low stubs. */
	if ((msr & 0x1u) || (msr & 0x40u)) {
		p.outcome = Outcome::UnsupportedMsr;
		return p;
	}
	const uint32_t slot = kind == Kind::Fp ? kFpTableSlotOffset : kTableSlotOffset;
	if (!rd || sentinel(sprg3) || sprg3 > 0xffffffffu - slot) {
		p.outcome = Outcome::NoTable;
		return p;
	}
	p.table_slot = sprg3 + slot;
	uint32_t handler = 0;
	if (!rd(p.table_slot, &handler, ctx) || sentinel(handler) || (handler & 3u)) {
		p.outcome = Outcome::NoHandler;
		return p;
	}
	p.handler = handler;
	if (kind == Kind::Fp) {
		if (prefix_matches(handler, kFpUnavailPrefix, rd, ctx))
			p.handler_kind = Handler::FpUnavail;
	} else if (prefix_matches(handler, kSharedEntryPrefix, rd, ctx)) {
		p.handler_kind = Handler::SharedEntry;
	} else if (prefix_matches(handler, kProbeEntryPrefix, rd, ctx)) {
		p.handler_kind = Handler::ProbeEntry;
	}
	if (p.handler_kind == Handler::None) {
		p.outcome = Outcome::UnknownHandler;
		return p;
	}
	/* FP Unavailable and AltiVec Unavailable take the same OEA transform
	 * (SRR0 = the instruction, SRR1 = MSR & keep, handler MSR = MSR & ~clear);
	 * ExcEnter's class only selects the table field, which is set to the
	 * resolved handler here. exc_core has no separate FP class to reuse. */
	ExcEntryTable table = {};
	table.vector_unavailable_entry = handler;
	const ExcTransition t = ExcEnter(pc, msr, EXC_VECTOR_UNAVAILABLE, &table);
	p.srr0 = t.srr0;
	p.srr1 = t.srr1;
	p.msr = t.msr;
	p.sprg1 = gpr1;
	p.sprg2 = lr;
	if (kind == Kind::Fp) {
		p.gpr1 = handler;          /* 0x800 stub: lwz r1,0x20(r1) */
		p.lr = kFpStubReturn;      /* ... blrl */
	} else {
		p.gpr1 = kVectorOffset;    /* 0xF20 stub: li r1,0xf20 */
		p.lr = handler;            /* dispatcher: mtlr r1; blr */
	}
	p.outcome = Outcome::Resolved;
	return p;
}

/* Back-compat for the AltiVec-only callers and tests. */
inline Plan prepare(uint32_t pc, uint32_t msr, uint32_t gpr1, uint32_t lr,
                    uint32_t sprg3, Read32 rd, void *ctx)
{
	return prepare(Kind::Vector, pc, msr, gpr1, lr, sprg3, rd, ctx);
}

/* ENV POLICY (#1286 default flip).  Both gates are ON by default; the NK's lazy AltiVec and FP
 * saves rely on the CPU raising Vector/FP Unavailable, and without it a task resumes with v0/f0
 * holding the VSCR/FPSCR image (#2051/#2053).
 *
 * Off spellings are the shared set (0/off/false/no, any case; MachineEnvValueIsOff for the
 * graduated selectors, NS_GUEST_CLOCK's host opt-out).  The two opt-outs are COUPLED: turning
 * either gate off turns both off.  Why: the only single-gate data (V-only, first #2051 A/B) had
 * 2/8 pre-[SYSV] bombs, and no single-gate configuration has been validated, so a user who
 * types NS_VEC_GATE=0 must land on the measured all-off arm, not an unmeasured half.  A
 * single-gate arm needs the explicit expert switch NS_LAZY_GATE_SPLIT=1, which makes each
 * variable independent (absent still = on).  Plain terms: one off switch, two names for it.
 *
 * What this does NOT establish: that the default is right on ROMs whose handlers are not
 * admitted (they run the permissive path, counted as refused_unknown_handler). */
enum class Source { Default, Env, Coupled, Split };
inline bool env_is_off(const char *v)
{
	if (!v || !*v)
		return false;
	static const char *const off[] = { "0", "off", "false", "no" };
	for (const char *o : off)
		if (strcasecmp(v, o) == 0)
			return true;
	return false;
}
inline bool env_set(const char *v) { return v && *v; }
/* The opcode harness (NS_TEST_HEX / NS_TEST_HEX_FILE, the same test main_unix.cpp uses for its
 * early harness path) keeps the default OFF.  It runs synthetic vectors under a synthetic MSR
 * with no NanoKernel, so an armed gate diverts FP/AltiVec words to a handler that does not
 * exist and changes what the equivalence vectors execute (measured: test-jit-vector-memory-
 * native fails with the default on).  Its gate tests opt in with an explicit =1, as before. */
inline bool opcode_harness(void)
{
	return env_set(getenv("NS_TEST_HEX")) || env_set(getenv("NS_TEST_HEX_FILE"));
}
inline bool split_requested(void)
{
	const char *v = getenv("NS_LAZY_GATE_SPLIT");
	return env_set(v) && !env_is_off(v);
}
/* Resolution for one gate given both raw values (pure; unit-tested). */
inline bool resolve(const char *self, const char *other, bool split, Source *src)
{
	const bool dflt = !opcode_harness();
	if (split) {
		if (src) *src = env_set(self) ? Source::Split : Source::Default;
		return env_set(self) ? !env_is_off(self) : dflt;
	}
	if (env_is_off(self) || env_is_off(other)) {
		if (src) *src = env_is_off(self) ? Source::Env : Source::Coupled;
		return false;
	}
	if (src) *src = env_set(self) ? Source::Env : Source::Default;
	return env_set(self) ? true : dflt;
}
inline const char *source_name(Source s)
{
	switch (s) {
	case Source::Default: return "default; NS_VEC_GATE=0 or NS_FP_GATE=0 turns both off";
	case Source::Env:     return "env";
	case Source::Coupled: return "coupled: the other gate's opt-out turns this one off too";
	case Source::Split:   return "env, NS_LAZY_GATE_SPLIT=1";
	}
	return "?";
}
inline bool requested(Source *src = nullptr)
{
	return resolve(getenv("NS_VEC_GATE"), getenv("NS_FP_GATE"), split_requested(), src);
}
/* DISARM ON AN UNRECOGNISED NK (#1286 default flip, reflection item 2).  Admission already
 * checks, per delivery, that [SPRG3+slot] names one of the three known handlers by its
 * 7-word prefix.  Without this, a NanoKernel whose handler differs (Outcome::UnknownHandler)
 * would stay armed and permissive forever: every gated word pays the MSR test and the
 * per-block bridge, the SUSPECTED 38-55x shape.  The first UnknownHandler refusal therefore
 * disarms that unit for the rest of the process, so an unrecognised NK gets the OLD
 * behaviour (every FP/AltiVec word runs whatever MSR says) at the old speed; the caller
 * requests a JIT flush so blocks compiled with the MSR test are retranslated without it.
 * NoTable / NoHandler do NOT disarm: they are the normal early-boot state before the NK has
 * published its table.  Both supported NewWorld ROMs (9.0.1 v02.27, 9.2.2 v02.28) carry
 * byte-identical admitted handlers at the same offsets (decoded ROMs, 2026-09-26), and
 * measured boots show refused_unknown_handler=0, so this does not fire on them.
 * Bit 0 = vector unit, bit 1 = FP unit. */
inline int &vec_override_for_test(void)
{
	static int ov = -1;
	return ov;
}
inline int &fp_override_for_test(void)
{
	static int ov = -1;
	return ov;
}
inline unsigned &disarm_bits(void)
{
	static unsigned bits = 0;   /* written and read on the CPU thread only */
	return bits;
}
inline bool disarmed(bool fp) { return (disarm_bits() & (fp ? 2u : 1u)) != 0; }
inline void disarm(bool fp) { disarm_bits() |= (fp ? 2u : 1u); }
inline bool armed_at_start(void)
{
	const int ov = vec_override_for_test();
	if (ov >= 0)
		return ov != 0;
	static int cached = -1;
	if (cached < 0)
		/* #2210: the NS_M18_VECTOR_LANE=1 conflict refusal went with that retired
		 * research lane; with the variable unset (every default and supported run)
		 * this is the same value as before. */
		cached = requested() ? 1 : 0;
	return cached != 0;
}
inline bool enabled(void) { return armed_at_start() && !disarmed(false); }
inline bool fp_requested(Source *src = nullptr)
{
	return resolve(getenv("NS_FP_GATE"), getenv("NS_VEC_GATE"), split_requested(), src);
}
inline bool fp_armed_at_start(void)
{
	const int ov = fp_override_for_test();
	if (ov >= 0)
		return ov != 0;
	static int cached = -1;
	if (cached < 0)
		cached = fp_requested() ? 1 : 0;
	return cached != 0;
}
inline bool fp_enabled(void) { return fp_armed_at_start() && !disarmed(true); }
inline bool any_enabled(void) { return enabled() || fp_enabled(); }

/* The single per-opcode question every lane asks while a gate is armed. */
inline bool is_gated(uint32_t op)
{
	return (enabled() && is_gated_altivec(op)) || (fp_enabled() && is_gated_fp(op));
}

}  // namespace ns_vec_gate
#endif
