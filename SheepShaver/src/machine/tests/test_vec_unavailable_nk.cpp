/* #1286 prototype: pure checks for the NS_VEC_GATE opcode set and F20 plan.
 * No ROM, no guest: a synthetic table and handler prefix in a local array. */
#include "vec_unavailable_nk.h"
#include "nk_phys_read.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
#include <initializer_list>
#include <map>

static unsigned checks;
static void check(bool ok, int line)
{
	++checks;
	if (!ok) { fprintf(stderr, "FAIL check=%u line=%d\n", checks, line); exit(3); }
}
#define CHECK(x) check((x), __LINE__)

/* A 64 KiB fake physical space at [0x10000, 0x20000). */
static uint32_t mem[0x4000];
static const uint32_t kBase = 0x10000u;
static bool rd(uint32_t a, uint32_t *out, void *)
{
	if (a < kBase || a - kBase >= sizeof mem || (a & 3u)) return false;
	*out = mem[(a - kBase) / 4u];
	return true;
}
static void put(uint32_t a, uint32_t v) { mem[(a - kBase) / 4u] = v; }

int main()
{
	using namespace ns_vec_gate;
	/* Opcode set. */
	CHECK(kTableSlotOffset == 0x3cu);
	CHECK((0xf00u >> 6 & 0xfcu) == kTableSlotOffset);   /* F00 shares the slot */
	CHECK(is_gated_altivec(0x10000604u));   /* mfvscr v0 (ROM 0x50323cd4) */
	CHECK(is_gated_altivec(0x10000644u));   /* mtvscr v0 */
	CHECK(is_gated_altivec(0x10a1102bu));   /* vperm v5,v1,v2,v0 */
	CHECK(is_gated_altivec(0x7c00180cu));   /* lvsl v0,0,r3 */
	CHECK(is_gated_altivec(0x7c00184cu));   /* lvsr */
	CHECK(is_gated_altivec(0x7c4918ceu));   /* lvx */
	CHECK(is_gated_altivec(0x7c0852ceu));   /* lvxl */
	CHECK(is_gated_altivec(0x7c4921ceu));   /* stvx */
	CHECK(is_gated_altivec(0x7c2413ceu));   /* stvxl */
	CHECK(is_gated_altivec(0x7c00488eu));   /* lvewx (NK probe 0x503113dc) */
	CHECK(is_gated_altivec(0x7c00498eu));   /* stvewx */
	CHECK(!is_gated_altivec(0x7c6302acu));  /* dst r3,r0,3 (0x500f50d4) */
	CHECK(!is_gated_altivec(0x7c0002ecu));  /* dstst */
	CHECK(!is_gated_altivec(0x7c00066cu));  /* dss */
	CHECK(!is_gated_altivec(0x7cc042a6u));  /* mfvrsave r6 */
	CHECK(!is_gated_altivec(0x7d2043a6u));  /* mtvrsave r9 */
	CHECK(!is_gated_altivec(0x7c0018aeu));  /* lbzx (X-form, XO 87) */
	CHECK(!is_gated_altivec(0x60000000u));

	/* Env policy, each arm in a fresh process so the cache starts cold. */
	/* #1286 default flip: absent/empty = ON; 0/off/false/no (any case) = off; any other
	 * non-empty value = on.  #2210 retired the research NS_M18_VECTOR_LANE and with it
	 * the conflict refusal: the last three rows pin that the variable is now IGNORED
	 * (they were {"1","1",false}, {"1","0",true}, {nullptr,"1",false} before). */
	struct { const char *gate, *lane; bool on; } env[] = {
		{nullptr, nullptr, true}, {"1", nullptr, true}, {"0", nullptr, false},
		{"", nullptr, true}, {"off", nullptr, false}, {"FALSE", nullptr, false},
		{"no", nullptr, false}, {"yes", nullptr, true},
		{"1", "1", true}, {"1", "0", true}, {nullptr, "1", true},
	};
	for (auto &e : env) {
		const pid_t child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			unsetenv("NS_FP_GATE");
			unsetenv("NS_LAZY_GATE_SPLIT");
			e.gate ? setenv("NS_VEC_GATE", e.gate, 1) : unsetenv("NS_VEC_GATE");
			e.lane ? setenv("NS_M18_VECTOR_LANE", e.lane, 1) : unsetenv("NS_M18_VECTOR_LANE");
			CHECK(enabled() == e.on);
			setenv("NS_VEC_GATE", e.on ? "0" : "1", 1);
			CHECK(enabled() == e.on);   /* cached once */
			_exit(0);
		}
		int status = 0;
		CHECK(waitpid(child, &status, 0) == child);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}

	/* Plan: shared entry. */
	const uint32_t sprg3 = 0x11360u, handler = 0x14240u, probe = 0x14bc0u;
	put(sprg3 + 0x3cu, handler);
	for (unsigned i = 0; i < kPrefixWords; ++i) put(handler + 4u * i, kSharedEntryPrefix[i]);
	for (unsigned i = 0; i < kPrefixWords; ++i) put(probe + 4u * i, kProbeEntryPrefix[i]);
	const uint32_t msr = 0x0000d032u, pc = 0x500f4fb8u, r1 = 0x0fd00000u, lr = 0x500f4e10u;
	Plan p = prepare(pc, msr, r1, lr, sprg3, rd, nullptr);
	CHECK(p.outcome == Outcome::Resolved);
	CHECK(p.handler_kind == Handler::SharedEntry);
	CHECK(p.table_slot == sprg3 + 0x3cu);
	CHECK(p.handler == handler);
	CHECK(p.srr0 == pc);                          /* restart the vector instruction */
	CHECK(p.srr1 == (msr & EXC_SRR1_KEEP_MASK));  /* VEC clear, low half kept */
	CHECK(p.msr == (msr & ~EXC_MSR_CLEAR_MASK));  /* IR/DR/EE/PR/FP/VEC cleared */
	CHECK((p.msr & 0x30u) == 0u);                 /* real mode for the handler */
	CHECK(p.sprg1 == r1 && p.sprg2 == lr);
	CHECK(p.gpr1 == 0xf20u);                      /* the selector cmpwi r8,0xf20 reads */
	CHECK(p.lr == handler);

	/* Plan: probe entry. */
	put(sprg3 + 0x3cu, probe);
	p = prepare(pc, msr, r1, lr, sprg3, rd, nullptr);
	CHECK(p.outcome == Outcome::Resolved && p.handler_kind == Handler::ProbeEntry);

	/* Refusals leave nothing to apply. */
	put(sprg3 + 0x3cu, 0x14300u);                 /* zeros: unknown code */
	CHECK(prepare(pc, msr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnknownHandler);
	put(sprg3 + 0x3cu, handler + 4u);             /* off-by-one-word entry */
	CHECK(prepare(pc, msr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnknownHandler);
	put(sprg3 + 0x3cu, 0u);
	CHECK(prepare(pc, msr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::NoHandler);
	put(sprg3 + 0x3cu, 0xdeadbeefu);
	CHECK(prepare(pc, msr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::NoHandler);
	put(sprg3 + 0x3cu, handler + 2u);
	CHECK(prepare(pc, msr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::NoHandler);
	put(sprg3 + 0x3cu, 0x90000000u);              /* unreadable handler */
	CHECK(prepare(pc, msr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnknownHandler);
	put(sprg3 + 0x3cu, handler);
	CHECK(prepare(pc, msr, r1, lr, 0u, rd, nullptr).outcome == Outcome::NoTable);
	CHECK(prepare(pc, msr, r1, lr, 0xffffffffu, rd, nullptr).outcome == Outcome::NoTable);
	CHECK(prepare(pc, msr, r1, lr, 0x90000000u, rd, nullptr).outcome == Outcome::NoHandler);
	CHECK(prepare(pc, msr, r1, lr, sprg3, nullptr, nullptr).outcome == Outcome::NoTable);
	CHECK(prepare(pc, msr | 0x40u, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnsupportedMsr);
	CHECK(prepare(pc, msr | 0x1u, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnsupportedMsr);
	/* A corrupted seventh word (the F20 selector compare) is refused. */
	put(handler + 24u, 0x2c080f00u);
	CHECK(prepare(pc, msr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnknownHandler);

	/* FP twin (#2053). */
	CHECK(kFpTableSlotOffset == 0x20u);
	CHECK(is_gated_fp(0xc8030000u));    /* lfd f0,0(r3) (0x500f4e68) */
	CHECK(is_gated_fp(0xd8240008u));    /* stfd f1,8(r4) (0x500f4e78) */
	CHECK(is_gated_fp(0xfc00048eu));    /* mffs f0 (0x50323a44) */
	CHECK(is_gated_fp(0xfdfefd8eu));    /* mtfsf 0xff,f31 */
	CHECK(is_gated_fp(0xec21102au));    /* fadds */
	CHECK(is_gated_fp(0x7c0004aeu));    /* lfdx */
	CHECK(is_gated_fp(0x7c0007aeu));    /* stfiwx */
	CHECK(!is_gated_fp(0x7c0018aeu));   /* lbzx */
	CHECK(!is_gated_fp(0x80030000u));   /* lwz */
	CHECK(!is_gated_fp(0x7c4918ceu));   /* lvx */
	for (uint32_t op : {0x10000604u, 0x7c4918ceu, 0x7c00180cu, 0xc8030000u, 0xfc00048eu, 0x7c0004aeu})
		CHECK(!(is_gated_fp(op) && is_gated_altivec(op)));   /* disjoint sets */
	{
		/* Coupled opt-outs: either gate's off value turns BOTH off, unless the expert
		 * NS_LAZY_GATE_SPLIT=1 makes them independent (single-gate arms are unvalidated). */
		struct { const char *fp, *vec, *split; bool fp_on, vec_on; } fenv[] = {
			{nullptr, nullptr, nullptr, true, true},
			{"0", nullptr, nullptr, false, false},
			{nullptr, "off", nullptr, false, false},
			{"1", "0", nullptr, false, false},
			{"0", nullptr, "1", false, true},
			{nullptr, "0", "1", true, false},
			{"1", "1", "0", true, true},
		};
		/* Disarm on an unrecognised NK: the unit drops out of is_gated(), the other stays. */
		{
			const pid_t child = fork();
			CHECK(child >= 0);
			if (child == 0) {
				unsetenv("NS_VEC_GATE"); unsetenv("NS_FP_GATE"); unsetenv("NS_LAZY_GATE_SPLIT");
				unsetenv("NS_M18_VECTOR_LANE"); unsetenv("NS_TEST_HEX"); unsetenv("NS_TEST_HEX_FILE");
				CHECK(enabled() && fp_enabled());
				disarm(true);
				CHECK(!fp_enabled() && fp_armed_at_start() && enabled() && disarmed(true));
				CHECK(!is_gated(0xd8240008u) && is_gated(0x7c4918ceu));
				disarm(false);
				CHECK(!enabled() && armed_at_start() && !any_enabled());
				_exit(0);
			}
			int status = 0;
			CHECK(waitpid(child, &status, 0) == child);
			CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		}
		/* The opcode harness keeps the default off; explicit =1 still arms there. */
		{
			const pid_t child = fork();
			CHECK(child >= 0);
			if (child == 0) {
				unsetenv("NS_VEC_GATE"); unsetenv("NS_FP_GATE"); unsetenv("NS_LAZY_GATE_SPLIT");
				unsetenv("NS_M18_VECTOR_LANE");
				setenv("NS_TEST_HEX_FILE", "/dev/null", 1);
				CHECK(!requested() && !fp_requested());
				setenv("NS_FP_GATE", "1", 1);
				CHECK(fp_requested() && !requested());
				_exit(0);
			}
			int status = 0;
			CHECK(waitpid(child, &status, 0) == child);
			CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		}
		for (auto &e : fenv) {
			const pid_t child = fork();
			CHECK(child >= 0);
			if (child == 0) {
				unsetenv("NS_M18_VECTOR_LANE");
				e.fp ? setenv("NS_FP_GATE", e.fp, 1) : unsetenv("NS_FP_GATE");
				e.vec ? setenv("NS_VEC_GATE", e.vec, 1) : unsetenv("NS_VEC_GATE");
				e.split ? setenv("NS_LAZY_GATE_SPLIT", e.split, 1) : unsetenv("NS_LAZY_GATE_SPLIT");
				CHECK(fp_enabled() == e.fp_on && enabled() == e.vec_on);
				CHECK(any_enabled() == (e.fp_on || e.vec_on));
				CHECK(is_gated(0xd8240008u) == e.fp_on && is_gated(0x7c4918ceu) == e.vec_on);
				_exit(0);
			}
			int status = 0;
			CHECK(waitpid(child, &status, 0) == child);
			CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		}
	}
	put(handler + 24u, kSharedEntryPrefix[6]);
	const uint32_t fph = 0x13da0u;
	for (unsigned i = 0; i < kPrefixWords; ++i) put(fph + 4u * i, kFpUnavailPrefix[i]);
	put(sprg3 + 0x20u, fph);
	const uint32_t fmsr = 0x0000d032u;
	p = prepare(Kind::Fp, 0x500f4e74u, fmsr, r1, lr, sprg3, rd, nullptr);
	CHECK(p.outcome == Outcome::Resolved && p.handler_kind == Handler::FpUnavail);
	CHECK(p.table_slot == sprg3 + 0x20u && p.handler == fph);
	CHECK(p.srr0 == 0x500f4e74u && p.srr1 == (fmsr & EXC_SRR1_KEEP_MASK));
	CHECK(p.msr == (fmsr & ~EXC_MSR_CLEAR_MASK));
	CHECK(p.sprg1 == r1 && p.sprg2 == lr && p.gpr1 == fph && p.lr == 0x824u);
	/* Each kind admits only its own handler identity. */
	put(sprg3 + 0x20u, handler);
	CHECK(prepare(Kind::Fp, pc, fmsr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnknownHandler);
	put(sprg3 + 0x3cu, fph);
	CHECK(prepare(Kind::Vector, pc, fmsr, r1, lr, sprg3, rd, nullptr).outcome == Outcome::UnknownHandler);

	/* #322: Audit 0x800 (FP) and 0xF20 (AltiVec) with nk_phys_read.h RAM-only
	 * limits and differing physical vs logical slot + handler-prefix views. */
	{
		struct SplitRam {
			uint32_t ram_base = 0x10000000u;
			uint32_t ram_size = 0x00100000u;
			uint32_t mmio_addr = 0x10050000u;
			uint32_t unreadable_page = 0x10060000u;
			std::map<uint32_t, uint32_t> phys;
			std::map<uint32_t, uint32_t> log;
			NkPhysPageCache cache;
			unsigned mmio_calls = 0;
			unsigned raw_reads = 0;
		} sr;

		auto phys_rd = [](uint32_t pa, uint32_t *out, void *ctx) -> bool {
			SplitRam *s = static_cast<SplitRam *>(ctx);
			return nk_phys_checked_read32(
				pa, out, NkPhysScope::MainRamOnly, s->ram_base, s->ram_size,
				[&](uint32_t a) { s->mmio_calls++; return a == s->mmio_addr; },
				[](uint32_t a) { return static_cast<uintptr_t>(a); },
				[&](uintptr_t h, size_t) {
					return (h & ~uintptr_t(0xfffu)) != s->unreadable_page;
				},
				&s->cache,
				[&](uint32_t a) {
					s->raw_reads++;
					auto it = s->phys.find(a);
					return it == s->phys.end() ? 0u : it->second;
				});
		};
		auto log_rd = [](uint32_t ea, uint32_t *out, void *ctx) -> bool {
			const SplitRam *s = static_cast<const SplitRam *>(ctx);
			if ((ea & 3u) != 0u) return false;
			auto it = s->log.find(ea);
			if (it == s->log.end()) return false;
			*out = it->second;
			return true;
		};

		const uint32_t tbl = 0x10010000u;
		const uint32_t phys_fp = 0x10020000u;
		const uint32_t phys_vec = 0x10021000u;
		const uint32_t stale_fp = 0x10022000u;
		const uint32_t stale_vec = 0x10023000u;
		for (unsigned i = 0; i < kPrefixWords; ++i) {
			sr.phys[phys_fp + 4u * i] = kFpUnavailPrefix[i];
			sr.phys[phys_vec + 4u * i] = kSharedEntryPrefix[i];
			/* Logical view at the same handler EA has corrupted/zero words. */
			sr.log[phys_fp + 4u * i] = (i == 0) ? 0u : kFpUnavailPrefix[i];
			sr.log[phys_vec + 4u * i] = (i == 6) ? 0x2c080f00u : kSharedEntryPrefix[i];
			/* Stale logical target carries its own prefix (distinct handler PC). */
			sr.log[stale_fp + 4u * i] = kFpUnavailPrefix[i];
			sr.log[stale_vec + 4u * i] = kSharedEntryPrefix[i];
		}

		/* (a) Differing logical slot = 0, (b) differing stale nonzero logical slot,
		 * (c) equal slot with differing logical handler-prefix words. */
		sr.phys[tbl + 0x20u] = phys_fp;
		sr.phys[tbl + 0x3cu] = phys_vec;
		for (uint32_t log_fp_slot : { 0u, stale_fp, phys_fp }) {
			sr.log[tbl + 0x20u] = log_fp_slot;
			const Plan p_phys = prepare(Kind::Fp, pc, fmsr, r1, lr, tbl, phys_rd, &sr);
			CHECK(p_phys.outcome == Outcome::Resolved && p_phys.handler_kind == Handler::FpUnavail);
			CHECK(p_phys.handler == phys_fp && p_phys.gpr1 == phys_fp && p_phys.lr == kFpStubReturn);
			const Plan p_log = prepare(Kind::Fp, pc, fmsr, r1, lr, tbl, log_rd, &sr);
			if (log_fp_slot == stale_fp)
				CHECK(p_log.outcome == Outcome::Resolved && p_log.handler == stale_fp);
			else
				CHECK(p_log.outcome != Outcome::Resolved);
		}
		for (uint32_t log_vec_slot : { 0u, stale_vec, phys_vec }) {
			sr.log[tbl + 0x3cu] = log_vec_slot;
			const Plan p_phys = prepare(Kind::Vector, pc, msr, r1, lr, tbl, phys_rd, &sr);
			CHECK(p_phys.outcome == Outcome::Resolved && p_phys.handler_kind == Handler::SharedEntry);
			CHECK(p_phys.handler == phys_vec && p_phys.gpr1 == kVectorOffset && p_phys.lr == phys_vec);
			const Plan p_log = prepare(Kind::Vector, pc, msr, r1, lr, tbl, log_rd, &sr);
			if (log_vec_slot == stale_vec)
				CHECK(p_log.outcome == Outcome::Resolved && p_log.handler == stale_vec);
			else
				CHECK(p_log.outcome != Outcome::Resolved);
		}

		/* RAM-only limit: kernel-data window [0x68ffe000, 0x69000000) is refused
		 * even if populated, unlike sc/DEC/EXT. */
		sr.phys[kNkKernelDataBase + 0x20u] = phys_fp;
		sr.phys[kNkKernelDataBase + 0x3cu] = phys_vec;
		CHECK(prepare(Kind::Fp, pc, fmsr, r1, lr, kNkKernelDataBase, phys_rd, &sr).outcome == Outcome::NoHandler);
		CHECK(prepare(Kind::Vector, pc, msr, r1, lr, kNkKernelDataBase, phys_rd, &sr).outcome == Outcome::NoHandler);

		/* MMIO and host-unreadable pages refuse cleanly without raw reads. */
		const unsigned reads_before = sr.raw_reads;
		CHECK(prepare(Kind::Fp, pc, fmsr, r1, lr, sr.mmio_addr - 0x20u, phys_rd, &sr).outcome == Outcome::NoHandler);
		CHECK(prepare(Kind::Vector, pc, msr, r1, lr, sr.unreadable_page, phys_rd, &sr).outcome == Outcome::NoHandler);
		CHECK(sr.raw_reads == reads_before);
	}

	printf("test_vec_unavailable_nk: %u checks passed\n", checks);
	return 0;
}
