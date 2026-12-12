/*
 *  guest_vec_route.h - architectural exception entry for a FOREIGN supervisor realm:
 *  enter the PHYSICAL vector (0x300, 0x400, ... 0xF20) and let the guest's own low
 *  memory stub dispatch, instead of SheepStation's NanoKernel-specific routes.
 *  DEFAULT ON; NS_EXC_GUEST_VECTORS=0 restores the previous behaviour everywhere.
 *
 *  WHY (technical). Every exception class this engine delivers (DSI, ISI, EXT, program,
 *  FP/AltiVec unavailable, DEC, sc) enters a handler it has resolved from NanoKernel
 *  structures: [KDP+slot], [SPRG3+slot] with a recognised handler prefix, the NK's
 *  admitted System/Alternate/MemRetry tables, the EWA geometry, and in places a KDP
 *  register-save shim that writes kernel data. That is right while the NanoKernel owns
 *  the CPU. Virtual PC 6.1 switches to its own world (measured, vpc14/vpc15,
 *  2026-12-12): its own SRs, BATs cleared, SDR1=0x00be0000, SPRG0=0x00bdc000,
 *  SPRG3=0x00bdcd50 (its own vector table with a handler in every slot), MSR 0x9933.
 *  Its first ISI (pc ee001b50) was refused by guest_isi_live's kernel authentication
 *  (outcome=6 reject=4) and the emulator aborted. On hardware the CPU simply vectors
 *  to physical 0x400; under Coherent Memory the NanoKernel's real stubs ARE resident
 *  in guest physical memory (vpc15 M-A: 0x300-0xC00 the full stub, 0xF00/0xF20 the
 *  short stub into the 0x180 dispatcher), and they index [SPRG3+slot] -- VPC's table.
 *  WHY (plain). When another operating system takes over the processor, deliver its
 *  interrupts the way the hardware does and let its own code decide where they go.
 *
 *  REALM (classify). FOREIGN iff ALL of:
 *    - the NanoKernel identity is in its default mode and established (kdp != 0);
 *    - SPRG0 != the identity KDP (the kernel's own pointer no longer names it);
 *    - the SDR1-derived KDP != the identity KDP (a foreign translation context is live:
 *      a kernel SDR1 with a stray SPRG0 stays Kernel, i.e. today's behaviour);
 *    - SPRG0 != the SDR1-derived KDP (that pair is an Init.s-order kernel relocation the
 *      late reconciliation in nk_kdp_identity.h promotes, never a foreign realm).
 *  Everything else is KERNEL and keeps today's code byte-for-byte. Foreign therefore
 *  implies ns_nk_identity_route_kdp() == 0, i.e. only cases the kernel routes already
 *  refused (RouteInvalid, fatal) change. The realm is decided from SPRG0/SDR1 BEFORE any
 *  route validation, never as "kernel authentication failed, so accept".
 *  NS_NK_KDP_FROM_SDR1=1 (identity escape) and a pre-identity boot are always Kernel.
 *
 *  STUB CHECK (check). Before entry the physical vector page must hold a recognised
 *  stub, decoded from mnemonics (ppc_encode.h, no ROM bytes here):
 *    Full     (vpc15 M-A, 0x300..0xC00, incl. 0x600): b .+8; b <any>; mtsprg1 r1; mflr r1;
 *             mtsprg2 r1; mfsprg3 r1; lwz r1,slot(r1); mtlr r1; blrl
 *             with slot = (vec >> 6) & 0xfc;
 *    Dispatch (0xF00/0xF20): mtsprg1 r1; li r1,vec; b 0x180, and the dispatcher at
 *             0x180 opens mtsprg2 r1; mfsprg3 r1; stw r2,0(r1); mfsprg2 r2.
 *  0xD00 (trace) has no measured shape and is refused; nothing raises it. 0x600
 *  (alignment) is admitted for the LE model's alignment interrupt (feat/ppc-le-mode
 *  le_alignment_interrupt(); merge hook: powerpc_cpu::guest_vector_route). An unreadable or different word is REFUSED: the caller fail-stops
 *  with a receipt and never falls back to a NanoKernel handler for a foreign context.
 *  The table slot the stub will load ([SPRG3+slot]; Dispatch also [SPRG3+0], where the
 *  dispatcher parks r2) must be readable guest memory holding an aligned non-sentinel
 *  word, so the stub cannot run off into an unmapped table. The HANDLER is not checked:
 *  it is the foreign system's own code, whose shape we have no right to require.
 *
 *  MSR BOUNDS. IP=1 vectors to 0xFFF00xxx (firmware, not measured) and ILE=1 would run
 *  the stub little-endian (no Mac OS or measured foreign system sets it): both are refused. The
 *  INTERRUPTED LE bit is fine: handlers run with LE = ILE = 0 (ExcEnter) and rfi
 *  restores the interrupted LE.
 *
 *  ENTRY CONTRACT. The caller applies exactly ExcEnter's architectural transition
 *  (SRR0, SRR1 incl. cause bits, MSR with IR=DR=0 and LE from ILE; plus DAR/DSISR for
 *  DSI) with PC = the physical vector. It does NOT pre-save SPRG1/SPRG2 or write r1/LR
 *  (the stub does that), and it writes no KDP, EWA or ECB data on the foreign context's
 *  behalf.
 *
 *  WHAT IT DOES NOT ESTABLISH. A routed delivery is not evidence the stub ran, the
 *  foreign handler accepted it, or that rfi returned. Physical fetch of IR=0 low PCs is
 *  the existing S1 path (ppc-cpu.cpp ns_s1_fetch_word); this header does not change it.
 *  Stock boots must show routed=0 in the exit summary (the stock-boot pass criterion).
 *
 *  Header-only, emulator-free (stdint/stdio/stdlib + nk_kdp_identity.h), so the ISI/DSI
 *  standalone fixtures and test_guest_vec_route can include it. Receipts/counters are
 *  one process-wide state (an inline function's static), CPU thread only.
 */
#ifndef NS_GUEST_VEC_ROUTE_H
#define NS_GUEST_VEC_ROUTE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ppc_encode.h"
#include "nk_kdp_identity.h"

namespace ns_guest_vec {

enum : uint32_t {
	kDsi = 0x300u, kIsi = 0x400u, kExt = 0x500u, kAlign = 0x600u, kProgram = 0x700u,
	kFpUnavail = 0x800u, kDec = 0x900u, kSc = 0xc00u, kTrace = 0xd00u,
	kPerfMon = 0xf00u, kVecUnavail = 0xf20u, kDispatcher = 0x180u
};

enum class Realm : uint8_t { Kernel = 0, Foreign = 1 };

/* Pure classification from values (unit-tested). identity_mode = the NK identity is in
 * its default mode (not the NS_NK_KDP_FROM_SDR1 escape). */
inline Realm classify_values(bool identity_mode, uint32_t kdp, uint32_t sdr1, uint32_t sprg0)
{
	if (!identity_mode || kdp == 0)
		return Realm::Kernel;
	const uint32_t derived = ns_nk_kdp_derive(sdr1);
	if (sprg0 == kdp || derived == kdp || sprg0 == derived)
		return Realm::Kernel;
	return Realm::Foreign;
}

/* The live classification against the process identity. Cheap (a few loads). */
inline Realm classify(uint32_t sdr1, uint32_t sprg0)
{
	NsNkKdpIdentity &s = ns_nk_kdp_identity_state();
	if (s.kdp == 0)   /* pre-identity, or the NS_NK_KDP_FROM_SDR1 escape (never establishes) */
		return Realm::Kernel;
	return classify_values(ns_nk_kdp_mode(s) == NS_NK_KDP_MODE_IDENTITY, s.kdp, sdr1, sprg0);
}

/* NS_EXC_GUEST_VECTORS: unset/"" or "1" = on (default), "0" = off, anything else -1. */
inline int gate_parse(const char *v)
{
	if (v == NULL || *v == '\0' || strcmp(v, "1") == 0) return 1;
	if (strcmp(v, "0") == 0) return 0;
	return -1;
}

enum class Shape : uint8_t { Full = 0, Dispatch = 1 };

enum class Refusal : uint8_t {
	None = 0,
	UnsupportedMsr,   /* IP=1 or ILE=1 */
	NoShape,          /* this vector has no admitted stub shape (0xD00, others) */
	StubUnreadable,   /* a stub/dispatcher word is not readable guest RAM */
	StubMismatch,     /* a word differs from the admitted shape */
	NoTable,          /* SPRG3 sentinel, or SPRG3+slot overflows */
	SlotInvalid       /* [SPRG3+slot] (or [SPRG3+0]) unreadable, sentinel or misaligned */
};
enum { kRefusals = 7 };

inline const char *refusal_name(Refusal r)
{
	switch (r) {
	case Refusal::None: return "none";
	case Refusal::UnsupportedMsr: return "unsupported-msr";
	case Refusal::NoShape: return "no-shape";
	case Refusal::StubUnreadable: return "stub-unreadable";
	case Refusal::StubMismatch: return "stub-mismatch";
	case Refusal::NoTable: return "no-table";
	default: return "slot-invalid";
	}
}

/* The admitted shape per vector (measured, vpc15 M-A). false: no admitted shape. */
inline bool admitted_shape(uint32_t vec, Shape *out)
{
	switch (vec) {
	case kDsi: case kIsi: case kExt: case kAlign: case kProgram: case kFpUnavail: case kDec:
	case kSc:
		*out = Shape::Full;
		return true;
	case kPerfMon: case kVecUnavail:
		*out = Shape::Dispatch;
		return true;
	default:
		return false;
	}
}

inline uint32_t slot_offset(uint32_t vec) { return (vec >> 6) & 0xfcu; }

/* The expected words. Full: 9 words at vec (word 1 is any plain `b`, checked apart).
 * Dispatch: 3 words at vec, 4 at 0x180. */
static const unsigned kFullWords = 9, kDispatchWords = 3, kDispatcherWords = 4;
inline uint32_t full_word(uint32_t vec, unsigned i)
{
	switch (i) {
	case 0: return ppc_encode::b(8);
	case 2: return ppc_encode::mtsprg(1, 1);
	case 3: return ppc_encode::mflr(1);
	case 4: return ppc_encode::mtsprg(2, 1);
	case 5: return ppc_encode::mfsprg(1, 3);
	case 6: return ppc_encode::lwz(1, (int32_t)slot_offset(vec), 1);
	case 7: return ppc_encode::mtlr(1);
	case 8: return ppc_encode::blrl();
	default: return 0;   /* word 1: any plain b */
	}
}
inline uint32_t dispatch_word(uint32_t vec, unsigned i)
{
	switch (i) {
	case 0: return ppc_encode::mtsprg(1, 1);
	case 1: return ppc_encode::addi(1, 0, (int32_t)vec);   /* li r1,vec */
	default: return ppc_encode::b((int32_t)kDispatcher - (int32_t)(vec + 8u));
	}
}
inline uint32_t dispatcher_word(unsigned i)
{
	switch (i) {
	case 0: return ppc_encode::mtsprg(2, 1);
	case 1: return ppc_encode::mfsprg(1, 3);
	case 2: return ppc_encode::stw(2, 0, 1);
	default: return ppc_encode::mfsprg(2, 2);
	}
}

/* Reader contract: false when pa is not safely readable guest RAM (aligned, not a
 * device, host-backed); no faults, no side effects. Reads are PHYSICAL. */
typedef bool (*Read32)(uint32_t pa, uint32_t *out, void *ctx);

inline bool sentinel(uint32_t v) { return v == 0u || v == 0xdeadbeefu || v == 0xffffffffu; }

static const uint32_t kMsrIp = 0x00000040u, kMsrIle = 0x00010000u;

struct Check {
	Refusal refusal;
	Shape shape;
	uint32_t vector_pa;   /* PC to enter on success */
	uint32_t bad_pa;      /* first failing address (receipts) */
	uint32_t bad_value;   /* what was read there, if readable */
	uint32_t want_value;  /* what the shape expects there (0 for "any b"/slot checks) */
	uint32_t slot_pa;     /* [SPRG3+slot] */
	uint32_t handler;     /* the slot word the stub will load (receipt only) */
};

/* msr is the interrupted MSR. Only IP=0 is admitted, so the page is at physical 0. */
inline Check check(uint32_t vec, uint32_t msr, uint32_t sprg3, Read32 rd, void *ctx)
{
	const uint32_t vector_base = 0;
	Check c;
	memset(&c, 0, sizeof c);
	c.vector_pa = vector_base + vec;
	if (msr & (kMsrIp | kMsrIle)) {
		c.refusal = Refusal::UnsupportedMsr;
		return c;
	}
	if (!admitted_shape(vec, &c.shape)) {
		c.refusal = Refusal::NoShape;
		return c;
	}
	const unsigned n = c.shape == Shape::Full ? kFullWords : kDispatchWords;
	for (unsigned i = 0; i < n + (c.shape == Shape::Dispatch ? kDispatcherWords : 0u); ++i) {
		const bool disp = i >= n;
		const uint32_t pa = disp ? vector_base + kDispatcher + 4u * (i - n) : c.vector_pa + 4u * i;
		uint32_t w = 0;
		if (!rd || !rd(pa, &w, ctx)) {
			c.refusal = Refusal::StubUnreadable;
			c.bad_pa = pa;
			return c;
		}
		const uint32_t want = disp ? dispatcher_word(i - n)
		                    : c.shape == Shape::Full ? full_word(vec, i) : dispatch_word(vec, i);
		const bool ok = (c.shape == Shape::Full && i == 1) ? ppc_encode::is_plain_b(w) : w == want;
		if (!ok) {
			c.refusal = Refusal::StubMismatch;
			c.bad_pa = pa;
			c.bad_value = w;
			c.want_value = want;
			return c;
		}
	}
	const uint32_t slot = slot_offset(vec);
	if (sentinel(sprg3) || sprg3 > 0xffffffffu - slot) {
		c.refusal = Refusal::NoTable;
		return c;
	}
	c.slot_pa = sprg3 + slot;
	uint32_t h = 0;
	if (!rd(c.slot_pa, &h, ctx) || sentinel(h) || (h & 3u)) {
		c.refusal = Refusal::SlotInvalid;
		c.bad_pa = c.slot_pa;
		c.bad_value = h;
		return c;
	}
	c.handler = h;
	uint32_t park = 0;
	if (c.shape == Shape::Dispatch && !rd(sprg3, &park, ctx)) {
		c.refusal = Refusal::SlotInvalid;
		c.bad_pa = sprg3;
		return c;
	}
	c.refusal = Refusal::None;
	return c;
}

/* ---- process state: gate, counters, receipts (CPU thread only) ---- */
static const unsigned kVecIndexes = 12;
inline unsigned vec_index(uint32_t vec)
{
	switch (vec) {
	case kDsi: return 0; case kIsi: return 1; case kExt: return 2; case kAlign: return 3;
	case kProgram: return 4; case kFpUnavail: return 5; case kDec: return 6; case kSc: return 7;
	case kTrace: return 8; case kPerfMon: return 9; case kVecUnavail: return 10;
	default: return 11;
	}
}
static const uint32_t kIndexVec[kVecIndexes] = {
	kDsi, kIsi, kExt, kAlign, kProgram, kFpUnavail, kDec, kSc, kTrace, kPerfMon, kVecUnavail, 0
};

struct State {
	int gate;                     /* -1 unread, 0 off, 1 on */
	bool armed_printed;
	void (*register_summary)(void);   /* glue installs its exit-dump registrar */
	uint64_t routed[kVecIndexes];
	uint64_t refused[kRefusals];
	uint64_t foreign_escaped;     /* foreign-realm events left on today's path (gate off) */
	uint64_t sc_foreign_sprg3;    /* foreign-realm sc kept on the [SPRG3+0x30] route */
};
inline State &state()
{
	static State s = { -1, false, NULL, {}, {}, 0, 0 };
	return s;
}

inline void summary(FILE *out)
{
	State &s = state();
	uint64_t routed = 0, refused = 0;
	for (unsigned i = 0; i < kVecIndexes; ++i) routed += s.routed[i];
	for (unsigned i = 0; i < kRefusals; ++i) refused += s.refused[i];
	fprintf(out, "[EXC-GUEST-VEC] summary gate=%s routed=%llu", s.gate == 0 ? "off" : "on",
	        (unsigned long long)routed);
	for (unsigned i = 0; i < kVecIndexes; ++i)
		if (s.routed[i])
			fprintf(out, " %04x=%llu", kIndexVec[i], (unsigned long long)s.routed[i]);
	fprintf(out, " refused=%llu", (unsigned long long)refused);
	for (unsigned i = 1; i < kRefusals; ++i)
		if (s.refused[i])
			fprintf(out, " %s=%llu", refusal_name((Refusal)i), (unsigned long long)s.refused[i]);
	fprintf(out, " foreign_escaped=%llu sc_foreign_sprg3=%llu\n",
	        (unsigned long long)s.foreign_escaped, (unsigned long long)s.sc_foreign_sprg3);
}
inline void summary_atexit(void) { summary(stderr); }

/* Read the gate once and print the arming line (the in-band witness that the summary's
 * routed=0 is a measurement). Called at the first realm check of any lane. */
inline bool enabled(void)
{
	State &s = state();
	if (__builtin_expect(s.gate >= 0, 1))
		return s.gate != 0;
	const char *v = getenv("NS_EXC_GUEST_VECTORS");
	const int p = gate_parse(v);
	if (p < 0)
		fprintf(stderr, "[EXC-GUEST-VEC] REFUSED: NS_EXC_GUEST_VECTORS=%s is not 0 or 1; "
		        "keeping the default (on)\n", v);
	s.gate = p == 0 ? 0 : 1;
	if (!s.armed_printed) {
		s.armed_printed = true;
		fprintf(stderr, "[EXC-GUEST-VEC] ARMED gate=%s (foreign realm: SPRG0 and SDR1 both off "
		        "the NanoKernel identity -> enter the physical vector; NS_EXC_GUEST_VECTORS=0 "
		        "restores the NanoKernel routes); summary at exit\n", s.gate ? "on" : "off");
		if (s.register_summary) s.register_summary();
		else atexit(summary_atexit);
	}
	return s.gate != 0;
}

/* The one question every lane asks. Kernel realm: never reads the gate's state beyond
 * the first arming call. Foreign with the gate off: counted, today's path. */
inline bool foreign_route(uint32_t sdr1, uint32_t sprg0)
{
	const bool on = enabled();
	if (__builtin_expect(classify(sdr1, sprg0) == Realm::Kernel, 1))
		return false;
	if (!on) {
		++state().foreign_escaped;
		return false;
	}
	return true;
}

inline void note_routed(uint32_t vec, uint32_t pc, uint32_t srr0, uint32_t msr, uint32_t sprg0,
                        uint32_t sprg3, const Check &c)
{
	const uint64_t n = ++state().routed[vec_index(vec)];
	if (n <= 16)
		fprintf(stderr, "[EXC-GUEST-VEC] vec=%04x realm=foreign pc=%08x srr0=%08x msr=%08x "
		        "sprg0=%08x sprg3=%08x stub=ok shape=%s entry=%08x slot=%08x handler=%08x #%llu%s\n",
		        vec, pc, srr0, msr, sprg0, sprg3, c.shape == Shape::Full ? "full" : "dispatch",
		        c.vector_pa, c.slot_pa, c.handler, (unsigned long long)n,
		        n == 16 ? " (later ones of this vector counted only)" : "");
}

/* Printed for every refusal (each is followed by a fail-stop, so it is bounded by one). */
inline void note_refused(uint32_t vec, uint32_t pc, uint32_t msr, uint32_t sprg0, uint32_t sprg3,
                         const Check &c, const char *lane)
{
	++state().refused[(unsigned)c.refusal % kRefusals];
	fprintf(stderr, "[EXC-GUEST-VEC] vec=%04x realm=foreign pc=%08x msr=%08x sprg0=%08x "
	        "sprg3=%08x stub=refused reason=%s at=%08x got=%08x want=%08x lane=%s -- a foreign "
	        "context is never handed to a NanoKernel route; STOP\n", vec, pc, msr, sprg0, sprg3,
	        refusal_name(c.refusal), c.bad_pa, c.bad_value, c.want_value, lane);
	fflush(stderr);
}

} // namespace ns_guest_vec

#endif /* NS_GUEST_VEC_ROUTE_H */
