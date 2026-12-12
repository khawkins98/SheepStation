/*
 *  test_ns_wp3_rfi_latch.cpp - #3116/#3220 WP3 latched real-mode RFI fast path
 *  unit tests + PML real-mode identity + production seam wiring checks.
 *
 *  Exercises the exact ns_wp3_rfi_latch.h state machine, compares
 *  ns_wp3_rfi_compute() bit-for-bit against ExcRfi(), validates
 *  pml_live_real_mode_page_identity() / g_pml_real_mode_identity_gen,
 *  and checks that ppc-execute.cpp, sheepshaver_glue.cpp, and main_unix.cpp
 *  keep all fast-path, invalidation, boot-reset, and exit-report seams wired.
 */
#include "ns_wp3_rfi_latch.h"
#include "exc_core.h"
#include "paged_mmu_live.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <vector>
#include <sstream>
#include <string>

static unsigned g_checks = 0;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

static std::string read_file(const char *path)
{
	std::ifstream f(path);
	CHECK(bool(f));
	std::ostringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static uint16_t host_to_be16(uint16_t v)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	return v;
#else
	return __builtin_bswap16(v);
#endif
}

static void test_rfi_compute_matches_exc_rfi()
{
	static_assert(NS_WP3_RFI_MSR_MASK == EXC_RFI_MSR_MASK,
	              "NS_WP3_RFI_MSR_MASK must match EXC_RFI_MSR_MASK");

	const uint32_t srr0s[] = {
		0x00000000u, 0x00000003u, 0x6806e1a0u, 0x6806e1a3u,
		0x00f24524u, 0x503165d8u, 0xfffffffcu, 0xffffffffu
	};
	const uint32_t msrs[] = {
		0x00000000u, 0x00001040u, 0x00009032u, 0x0000d032u,
		0x0200f072u, 0x0000f077u, 0xffffffffu, 0x5a5a5a5au,
		0xa5a5a5a5u
	};
	for (uint32_t srr0 : srr0s) {
		for (uint32_t srr1 : msrs) {
			for (uint32_t old_msr : msrs) {
				uint32_t pc_ref = 0, msr_ref = 0;
				uint32_t pc_fast = 0, msr_fast = 0;
				ExcRfi(srr0, srr1, old_msr, &pc_ref, &msr_ref);
				ns_wp3_rfi_compute(srr0, srr1, old_msr, &pc_fast, &msr_fast);
				CHECK(pc_fast == pc_ref);
				CHECK(msr_fast == msr_ref);
			}
		}
	}

	/* Deterministic PRNG sweep across 1024 arbitrary triples. */
	uint32_t x = 0x12345678u;
	auto next = [&]() {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		return x;
	};
	for (int i = 0; i < 1024; ++i) {
		const uint32_t srr0 = next();
		const uint32_t srr1 = next();
		const uint32_t old_msr = next();
		uint32_t pc_ref = 0, msr_ref = 0;
		uint32_t pc_fast = 0, msr_fast = 0;
		ExcRfi(srr0, srr1, old_msr, &pc_ref, &msr_ref);
		ns_wp3_rfi_compute(srr0, srr1, old_msr, &pc_fast, &msr_fast);
		CHECK(pc_fast == pc_ref);
		CHECK(msr_fast == msr_ref);
	}
}

static void test_seal_rejections_and_fast_eligibility()
{
	NsWp3RfiLatchState s = {};
	alignas(4096) uint8_t live_page[4096] = {};
	alignas(4096) uint8_t forge_page[4096] = {};

	const uint32_t sdr1 = 0x0fe00000u;
	const uint32_t ext_rfi = 0x00f24524u;
	const uint32_t reload_end = 0x00f24528u;
	const uint32_t live_edp = 0x0fdff000u;
	const uint32_t forge_edp = 0x68fff000u;

	/* Unsealed: never fast-eligible. */
	CHECK(!ns_wp3_rfi_latch_fast_eligible(s, sdr1, 0x00001040u, reload_end, 0));

	/* Rejections on invalid inputs. */
	CHECK(!ns_wp3_rfi_latch_try_seal(s, 0, 0x1040u, ext_rfi, reload_end, 0,
	                                 live_edp, forge_edp, live_page, forge_page, true, true, true));
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, 0, reload_end, 0,
	                                 live_edp, forge_edp, live_page, forge_page, true, true, true));
	/* DR=1 must not seal. */
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1050u, ext_rfi, reload_end, 0,
	                                 live_edp, forge_edp, live_page, forge_page, true, true, true));
	/* Below S1 lowmem bound (< 0x00c00000). */
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, ext_rfi, reload_end, 0,
	                                 0x00bff000u, forge_edp, live_page, forge_page, true, true, true));
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, ext_rfi, reload_end, 0,
	                                 live_edp, 0x00100000u, live_page, forge_page, true, true, true));
	/* live_edp == forge_edp (e.g. NS_M18_NK_KDP_LIVE=0). */
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, ext_rfi, reload_end, 0,
	                                 forge_edp, forge_edp, live_page, forge_page, true, true, true));
	/* Unaligned pages. */
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, ext_rfi, reload_end, 0,
	                                 live_edp + 4u, forge_edp, live_page, forge_page, true, true, true));
	/* Null host pointers. */
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, ext_rfi, reload_end, 0,
	                                 live_edp, forge_edp, nullptr, forge_page, true, true, true));
	CHECK(!ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, ext_rfi, reload_end, 0,
	                                 live_edp, forge_edp, live_page, nullptr, true, true, true));
	CHECK(s.latched_sdr1 == 0 && s.seal_count == 0);

	/* Valid seal succeeds. */
	CHECK(ns_wp3_rfi_latch_try_seal(s, sdr1, 0x1040u, ext_rfi, reload_end, 7u,
	                                live_edp, forge_edp, live_page, forge_page,
	                                true, true, true));
	CHECK(s.latched_sdr1 == sdr1);
	CHECK(s.seal_count == 1);
	CHECK(s.live_ipl_addr == live_edp + 0x70u);
	CHECK(s.forge_ipl_addr == forge_edp + 0x70u);

	/* Fast-eligibility checks. */
	CHECK(ns_wp3_rfi_latch_fast_eligible(s, sdr1, 0x00001040u, reload_end, 7u));
	CHECK(!ns_wp3_rfi_latch_fast_eligible(s, sdr1 + 0x10000u, 0x00001040u, reload_end, 7u));
	/* DR=1 falls back WITHOUT invalidating the latch. */
	CHECK(!ns_wp3_rfi_latch_fast_eligible(s, sdr1, 0x00009032u, reload_end, 7u));
	CHECK(s.latched_sdr1 == sdr1 && s.invalidations == 0);
	/* reload_end change or pml_gen change falls back. */
	CHECK(!ns_wp3_rfi_latch_fast_eligible(s, sdr1, 0x00001040u, 0u, 7u));
	CHECK(!ns_wp3_rfi_latch_fast_eligible(s, sdr1, 0x00001040u, reload_end, 8u));
}

static void test_ipl_sync_and_swi_zero_check()
{
	NsWp3RfiLatchState s = {};
	alignas(4096) uint8_t live_page[4096] = {};
	alignas(4096) uint8_t forge_page[4096] = {};

	CHECK(ns_wp3_rfi_latch_try_seal(s, 0x0fe00000u, 0x1040u, 0x00f24524u, 0x00f24528u, 1u,
	                                0x0fdff000u, 0x68fff000u, live_page, forge_page,
	                                true, true, true));

	/* Equal IPL halfwords: no copy. */
	*s.live_ipl_host = host_to_be16(0x0000u);
	*s.forge_ipl_host = host_to_be16(0x0000u);
	uint16_t copied = 0xbeefu;
	CHECK(!ns_wp3_rfi_latch_ipl_sync(s, &copied));
	CHECK(s.ipl_copies == 0 && copied == 0xbeefu);

	/* Unequal IPL halfword: copies big-endian bytes and reports host value. */
	*s.live_ipl_host = host_to_be16(0x0107u);
	CHECK(ns_wp3_rfi_latch_ipl_sync(s, &copied));
	CHECK(s.ipl_copies == 1);
	CHECK(copied == 0x0107u);
	CHECK(*s.forge_ipl_host == host_to_be16(0x0107u));
	CHECK(forge_page[0x70] == 0x01u && forge_page[0x71] == 0x07u);

	/* Repeat sync when equal again: no-op. */
	CHECK(!ns_wp3_rfi_latch_ipl_sync(s, &copied));
	CHECK(s.ipl_copies == 1);

	/* SWI mailbox zero check (offset +0x1d0). */
	uint32_t *live_swi = reinterpret_cast<uint32_t *>(live_page + 0x1d0u);
	uint32_t *forge_swi = reinterpret_cast<uint32_t *>(forge_page + 0x1d0u);
	*live_swi = 0u;
	*forge_swi = 0u;
	CHECK(!ns_wp3_rfi_latch_swi_nonzero(s));

	*live_swi = 0x01000000u;
	CHECK(ns_wp3_rfi_latch_swi_nonzero(s));

	*live_swi = 0u;
	*forge_swi = 0x02000000u;
	CHECK(ns_wp3_rfi_latch_swi_nonzero(s));

	*live_swi = 0x03000000u;
	CHECK(ns_wp3_rfi_latch_swi_nonzero(s));

	*live_swi = 0u;
	*forge_swi = 0u;
	CHECK(!ns_wp3_rfi_latch_swi_nonzero(s));
}

static void test_invalidation_reset_and_blocked()
{
	NsWp3RfiLatchState s = {};
	alignas(4096) uint8_t live_page[4096] = {};
	alignas(4096) uint8_t forge_page[4096] = {};

	CHECK(ns_wp3_rfi_latch_try_seal(s, 0x0fe00000u, 0x1040u, 0x00f24524u, 0x00f24528u, 1u,
	                                0x0fdff000u, 0x68fff000u, live_page, forge_page,
	                                true, true, true));
	s.ipl_fast_logged = 5;

	/* mtsdr1 invalidation increments invalidations and clears pointers. */
	ns_wp3_rfi_latch_invalidate(s);
	CHECK(s.latched_sdr1 == 0 && s.invalidations == 1);
	CHECK(s.live_ipl_host == nullptr && s.forge_ipl_host == nullptr);
	CHECK(s.live_swi_host == nullptr && s.forge_swi_host == nullptr);

	/* Repeated invalidation while unlatched does not double-count. */
	ns_wp3_rfi_latch_invalidate(s);
	CHECK(s.invalidations == 1);

	/* Re-seal and boot-latch reset clears ipl_fast_logged too. */
	CHECK(ns_wp3_rfi_latch_try_seal(s, 0x1fe00000u, 0x1040u, 0x00f24524u, 0x00f24528u, 2u,
	                                0x1fdff000u, 0x68fff000u, live_page, forge_page,
	                                true, true, true));
	CHECK(s.seal_count == 2);
	ns_wp3_rfi_latch_reset_boot(s);
	CHECK(s.latched_sdr1 == 0 && s.invalidations == 2 && s.ipl_fast_logged == 0);

	/* Blocking after seal invalidates and prevents future seals. */
	CHECK(ns_wp3_rfi_latch_try_seal(s, 0x1fe00000u, 0x1040u, 0x00f24524u, 0x00f24528u, 2u,
	                                0x1fdff000u, 0x68fff000u, live_page, forge_page,
	                                true, true, true));
	ns_wp3_rfi_latch_set_blocked(s, "edp-redirect");
	CHECK(s.blocked && strcmp(s.blocked_reason, "edp-redirect") == 0);
	CHECK(s.latched_sdr1 == 0 && s.invalidations == 3);
	CHECK(!ns_wp3_rfi_latch_try_seal(s, 0x1fe00000u, 0x1040u, 0x00f24524u, 0x00f24528u, 2u,
	                                 0x1fdff000u, 0x68fff000u, live_page, forge_page,
	                                 true, true, true));
}

static void test_stage6_one_page_seal_and_invalidation()
{
	NsWp3RfiLatchState s = {};
	const uint32_t sdr1 = 0x0fe00000u;
	const uint32_t ext_rfi = 0x00f24524u;
	const uint32_t reload_end = 0x00f24528u;
	const uint32_t live_edp = 0x0fdff000u;

	/* Reject invalid inputs. */
	CHECK(!ns_wp3_rfi_latch_try_seal_one_page(s, 0, 0x1040u, ext_rfi, reload_end, 1u, live_edp, true));
	CHECK(!ns_wp3_rfi_latch_try_seal_one_page(s, sdr1, 0x1040u, 0, reload_end, 1u, live_edp, true));
	CHECK(!ns_wp3_rfi_latch_try_seal_one_page(s, sdr1, 0x1050u, ext_rfi, reload_end, 1u, live_edp, true));
	CHECK(!ns_wp3_rfi_latch_try_seal_one_page(s, sdr1, 0x1040u, ext_rfi, reload_end, 1u, 0x00bff000u, true));
	CHECK(!ns_wp3_rfi_latch_try_seal_one_page(s, sdr1, 0x1040u, ext_rfi, reload_end, 1u, live_edp + 4u, true));
	CHECK(s.latched_sdr1 == 0 && s.sealed_edp_live == 0 && s.seal_count == 0);

	/* Valid Stage 6 one-page seal: disables K6/K8, seals no host pointers, binds sealed_edp_live. */
	CHECK(ns_wp3_rfi_latch_try_seal_one_page(s, sdr1, 0x1040u, ext_rfi, reload_end, 5u, live_edp, true));
	CHECK(s.latched_sdr1 == sdr1 && s.seal_count == 1);
	CHECK(s.sealed_edp_live == live_edp);
	CHECK(!s.ipl_mirror_enabled && !s.swi_mailbox_enabled);
	CHECK(s.live_ipl_host == nullptr && s.forge_ipl_host == nullptr);
	CHECK(s.live_swi_host == nullptr && s.forge_swi_host == nullptr);
	CHECK(s.notify_pml_msr);
	CHECK(ns_wp3_rfi_latch_fast_eligible(s, sdr1, 0x1040u, reload_end, 5u));

	/* mtsdr1 invalidation and Restart boot reset both clear sealed_edp_live. */
	ns_wp3_rfi_latch_invalidate(s);
	CHECK(s.latched_sdr1 == 0 && s.sealed_edp_live == 0 && s.invalidations == 1);

	CHECK(ns_wp3_rfi_latch_try_seal_one_page(s, 0x1fe00000u, 0x1040u, ext_rfi, reload_end, 6u, 0x1fdff000u, true));
	CHECK(s.sealed_edp_live == 0x1fdff000u && s.seal_count == 2);
	ns_wp3_rfi_latch_reset_boot(s);
	CHECK(s.latched_sdr1 == 0 && s.sealed_edp_live == 0 && s.invalidations == 2);

	/* Blocked state (e.g. legacy NS_M18_EDP_REDIRECT=1) refuses one-page seal too. */
	ns_wp3_rfi_latch_set_blocked(s, "edp-redirect");
	CHECK(!ns_wp3_rfi_latch_try_seal_one_page(s, sdr1, 0x1040u, ext_rfi, reload_end, 5u, live_edp, true));
	CHECK(s.latched_sdr1 == 0 && s.sealed_edp_live == 0);
}

static void test_pml_real_mode_page_identity()
{
	pml_live_reset();
	pml_set_identity_verify(pml_live(), 0);
	pml_set_identity_page_profile(0);

	uint32_t gen0 = 0, gen1 = 0;
	/* Unaligned page rejected. */
	CHECK(!pml_live_real_mode_page_identity(0x68fff070u, &gen0));

	/* Clean state: both EDP pages are real-mode identity. */
	CHECK(pml_live_real_mode_page_identity(0x0fdff000u, &gen0));
	CHECK(pml_live_real_mode_page_identity(0x68fff000u, &gen1));
	CHECK(gen0 == gen1 && gen0 == g_pml_real_mode_identity_gen);

	/* Non-overlapping OF map bumps gen, but EDP pages remain identity. */
	pml_record_of_map(pml_live(), 0x50000000u, 0x50000000u, 0x10000u, 0);
	CHECK(g_pml_real_mode_identity_gen != gen0);
	uint32_t gen_after_nonoverlap = 0;
	CHECK(pml_live_real_mode_page_identity(0x68fff000u, &gen_after_nonoverlap));
	CHECK(gen_after_nonoverlap == g_pml_real_mode_identity_gen);

	/* Overlapping OF map rejects the overlapped page and bumps gen. */
	pml_record_of_map(pml_live(), 0x68ffe000u, 0x0fdfe000u, 0x2000u, 0);
	CHECK(g_pml_real_mode_identity_gen != gen_after_nonoverlap);
	CHECK(!pml_live_real_mode_page_identity(0x68fff000u, nullptr));
	CHECK(pml_live_real_mode_page_identity(0x0fdff000u, nullptr));

	/* Reset clears OF maps and bumps gen. */
	const uint32_t gen_before_reset = g_pml_real_mode_identity_gen;
	pml_live_reset();
	CHECK(g_pml_real_mode_identity_gen != gen_before_reset);
	CHECK(pml_live_real_mode_page_identity(0x68fff000u, nullptr));

	/* verify_identity=1 rejects and bumps gen. */
	const uint32_t gen_before_verify = g_pml_real_mode_identity_gen;
	pml_set_identity_verify(pml_live(), 1);
	CHECK(g_pml_real_mode_identity_gen != gen_before_verify);
	CHECK(!pml_live_real_mode_page_identity(0x68fff000u, nullptr));
	pml_set_identity_verify(pml_live(), 0);
	CHECK(pml_live_real_mode_page_identity(0x68fff000u, nullptr));

	/* identity_page_profile=1 rejects and bumps gen. */
	const uint32_t gen_before_prof = g_pml_real_mode_identity_gen;
	pml_set_identity_page_profile(1);
	CHECK(g_pml_real_mode_identity_gen != gen_before_prof);
	CHECK(!pml_live_real_mode_page_identity(0x68fff000u, nullptr));
	pml_set_identity_page_profile(0);
	CHECK(pml_live_real_mode_page_identity(0x68fff000u, nullptr));
}

static void test_production_wiring()
{
	const std::string exec = read_file("../kpx_cpu/src/cpu/ppc/ppc-execute.cpp");
	const std::string glue = read_file("../kpx_cpu/sheepshaver_glue.cpp");
	const std::string main_unix = read_file("../Unix/main_unix.cpp");

	/* execute_mtspr SPR_SDR1 invalidates rfi-latch. */
	CHECK(exec.find("ns_wp3_rfi_latch_invalidate(ns_wp3_rfi_latch_state());") != std::string::npos);

	/* execute_rfi has both fast path and real-mode seal hook before ExcRfi. */
	const size_t rfi_fn = exec.find("void powerpc_cpu::execute_rfi(uint32 opcode)");
	CHECK(rfi_fn != std::string::npos);
	const size_t fast_at = exec.find("ns_wp3_rfi_latch_fast_eligible(", rfi_fn);
	const size_t seal_at = exec.find("ns_wp3_rfi_latch_try_seal_live(", rfi_fn);
	const size_t exc_rfi_at = exec.find("ExcRfi(rfi_srr0, rfi_srr1, old_msr, &new_pc, &new_msr);", rfi_fn);
	CHECK(fast_at != std::string::npos && seal_at != std::string::npos && exc_rfi_at != std::string::npos);
	CHECK(fast_at < seal_at && seal_at < exc_rfi_at);

	/* Legacy NS_M18_EDP_REDIRECT=1 stays blocked while Stage 6 edp-one-page seals on sealed_edp_live. */
	CHECK(exec.find("if (ns_edp_redirect_armed != 0 && !ns_edp_stage6_armed)") != std::string::npos);
	CHECK(exec.find("ns_edp_redirect_live_edp == rfi_latch.sealed_edp_live &&") != std::string::npos);
	CHECK(exec.find("ns_wp3_rfi_latch_try_seal_one_page(") != std::string::npos);

	/* Both boot-latch reset seams in sheepshaver_glue.cpp reset rfi-latch. */
	const size_t reset1 = glue.find("ns_wp3_rfi_latch_reset_boot(ns_wp3_rfi_latch_state());");
	CHECK(reset1 != std::string::npos);
	const size_t reset2 = glue.find("ns_wp3_rfi_latch_reset_boot(ns_wp3_rfi_latch_state());", reset1 + 1);
	CHECK(reset2 != std::string::npos);

	/* main_unix.cpp registers the named exit dump when rfi-latch is selected. */
	CHECK(main_unix.find("NSExitDumpRegisterNamed(\"ns_wp3_rfi_latch_report_exit\", ns_wp3_rfi_latch_report_exit);")
	      != std::string::npos);
}

/* Hook parity (#3237 default-on prerequisite). The fast path returns before every
 * slow-path hook in execute_rfi, so a hook added there later would be skipped silently
 * whenever the latch is sealed. This pins the exact set of calls in the slow path (from
 * the slow_calls++ after the fast return to execute_rfi's final return) and, for each,
 * the reviewed reason the fast path may skip it, with a source witness that must still
 * exist. A new call fails here until someone decides its fast-path handling; a removed
 * one fails until the table is trimmed. It checks names in source, not behaviour: the
 * witness proves the interlock/replication text exists, not that it runs. */
struct RfiHook { const char *name; const char *why; const char *witness; };
static const RfiHook kRfiSlowHooks[] = {
	/* Register accessors and the latch's own entry points: no side effect to replicate. */
	{"pc", "accessor", ""}, {"regs", "accessor", ""}, {"cr", "accessor", ""},
	{"get", "accessor", ""}, {"gpr", "accessor", ""}, {"lr", "accessor", ""},
	{"regs_ptr", "accessor", ""}, {"__builtin_expect", "hint", ""},  /* uint32 cast left with closing-rfi, #2210 */
	{"ns_wp3_rfi_latch", "latch selector", ""},
	{"ns_nk_identity_kernel_context", "seal only, changing SDR1 invalidates the latch",
	 "ns_nk_identity_kernel_context(regs().sdr1))\n\t\tns_wp3_rfi_latch_try_seal_live("},
	{"ns_wp3_rfi_latch_try_seal_live", "the seal itself", ""},
	/* Replicated in the fast path. */
	{"ExcRelocatedNkRfiPC", "fast path re-checks reload_end and compares the cached ext_rfi_pc",
	 "g_exc_riser_window.reload_end,"},
	{"ns_m18_ipl_mirror_ext_rfi", "replicated by the direct-pointer IPL sync",
	 "ns_wp3_rfi_latch_ipl_sync(rfi_latch, &copied)"},
	{"ns_m18_swi_mailbox_deliver", "zero short-circuit, else delegated unchanged",
	 "ns_m18_swi_mailbox_deliver(cur_sdr1);"},
	{"ExcRfi", "replicated by ns_wp3_rfi_compute (static_assert on the mask)",
	 "ns_wp3_rfi_compute(rfi_srr0, rfi_srr1, old_msr, &next_pc, &next_msr);"},
	{"load", "DEC observation gate replicated on both RFI paths; qualified below",
	 "const uint64_t dec_token = wp4_dec_frame::active.load() ?"},
	{"wp4_dec_frame::rfi_before_active", "DEC actual operands observed on both paths",
	 "old_msr,next_pc,next_msr,true}) : 0;"},
	{"wp4_dec_frame::rfi_after_active", "DEC committed readback observed on both paths",
	 "if (dec_token) wp4_dec_frame::rfi_after_active(dec_token,regs_ptr());"},
	{"set_msr_architectural", "replicated: MSR store plus pml_live_notify_msr (seal requires the gate open)",
	 "pml_live_notify_msr(next_msr);"},
	{"represent_msr_irq", "replicated on the EE 0->1 edge", "MsrIrqSite::rfi))\n\t\t\t\tpresent_exact_msr_irq();"},
	{"present_exact_msr_irq", "replicated with represent_msr_irq", "present_exact_msr_irq();"},
	/* Checked on every fast rfi. */
	{"ns_ext_eoi_rfi_stage", "fast path requires a zero sample budget", "g_ext_eoi_rfi_sample_budget == 0 &&"},
	{"wp4_ext_trial::rfi", "fast path requires the trial inactive", "!wp4_ext_trial::active &&"},
	/* Interlocked off before the first seal (ns_wp3_rfi_latch_interlock_reason). */
	{"ns_ct_priv", "contract tripwire interlock", "return \"contract-tripwire\";"},
	{"RomCompatDirectExternalIntRfiPC", "direct-ext-rfi ROM interlock", "return \"direct-ext-rfi\";"},
	{"ns_m18_swi_mailbox_deliver_v0213", "v02.13 interlock", "return \"rom-v0213\";"},
	{"getenv", "diagnostic blocks (cr2 trace cap, rfi compare spec)", "return \"cr2-rfi-trace\";"},
	{"atoi", "cr2 trace cap", "return \"cr2-rfi-trace\";"},
	{"sscanf", "rfi compare spec", "return \"diag-rfi-compare\";"},
	{"fprintf", "diagnostic blocks only", "return \"diag-rfi-probe\";"},
	{"fflush", "diagnostic blocks only", "return \"diag-rfi-probe\";"},
	{"MachineEnvFlag", "diag probe flag", "return \"diag-rfi-probe\";"},
	{"vm_read_memory_4", "diag probe/compare reads", "return \"diag-rfi-probe\";"},
	{"vm_phys_read_memory_4", "diag compare reads", "return \"diag-rfi-compare\";"},
	{"ns_chrp_transition_rfi_pre_observe", "chrp-transition interlock", "return \"chrp-transition\";"},
	{"ns_chrp_transition_rfi_post_observe", "chrp-transition interlock", "return \"chrp-transition\";"},
	/* #2210: the vector-restart observer hook and the closing-rfi receipt (with its
	 * "closing-rfi" interlock) left execute_rfi with the research vector lane. */
	{"ns_nk_copy_access::on_rfi", "nk-copy-access interlock", "return \"nk-copy-access\";"},
	{"ns_m18_2337_history_note", "2337-history interlock", "return \"2337-history\";"},
	{"ns_dr_rac_rfi_census_committed", "no-op unless dr-stack-transition (interlock)",
	 "return \"dr-stack-transition\";"},
	{"ns_dr_rac_rfi_committed", "no-op unless dr-stack-transition (interlock)",
	 "return \"dr-stack-transition\";"},
};

static std::string strip_comments_and_strings(const std::string &in)
{
	std::string out;
	for (size_t i = 0; i < in.size(); ) {
		if (in.compare(i, 2, "/*") == 0) {
			const size_t e = in.find("*/", i + 2);
			i = e == std::string::npos ? in.size() : e + 2;
			out += ' ';
		} else if (in.compare(i, 2, "//") == 0) {
			const size_t e = in.find('\n', i);
			i = e == std::string::npos ? in.size() : e;
		} else if (in[i] == '\'') {   /* char literal, e.g. '"' */
			for (++i; i < in.size() && in[i] != '\''; ++i)
				if (in[i] == '\\') ++i;
			++i;
			out += "' '";
		} else if (in[i] == '"') {
			for (++i; i < in.size() && in[i] != '"'; ++i)
				if (in[i] == '\\') ++i;
			++i;
			out += "\"\"";
		} else {
			out += in[i++];
		}
	}
	return out;
}

/* One level down: set_msr_architectural is the one slow-path callee whose hooks the fast
 * path replaces with a bare MSR store (plus the pml notify), so its calls are pinned too.
 * Deeper callees are not walked; that limit is deliberate and stated here. */
static const RfiHook kSetMsrHooks[] = {
	{"__builtin_expect", "hint", ""}, {"regs", "accessor", ""}, {"regs_ptr", "accessor", ""},
	{"pc", "accessor", ""},
	{"ns_copy_call_observer_invalidate", "copy-call-observer interlock", "return \"copy-call-observer\";"},
	{"native_transition", "NsNativeTransitionCapture: native-transition interlock",
	 "return \"native-transition-observer\";"},
	{"committed", "NsNativeTransitionCapture: native-transition interlock",
	 "return \"native-transition-observer\";"},
	{"ExcEdgeReRaise", "line-witness only: wp3-line-witness interlock", "return \"wp3-line-witness\";"},
	{"ns_wp3_line_witness::ee_rise", "wp3-line-witness interlock", "return \"wp3-line-witness\";"},
	{"ExcAsyncPending", "line-witness only: wp3-line-witness interlock", "return \"wp3-line-witness\";"},
	{"PagedMmuEnabled", "pml gate: seal requires it open (test_xlate_s3_pr1_wiring pins the copy)", ""},
	{"ns_core99_native_engine_active", "pml gate term", ""},
	{"newsheep::nkdr::internal::guest_dsi_live_route_enabled", "pml gate term", ""},
	{"newsheep::nkdr::internal::guest_isi_live_route_requested", "pml gate term", ""},
	{"ppc_le_edge_note", "replicated on byte-order changes",
	 "ppc_le_edge_note(old_msr, next_msr, \"execute_rfi\", cur_pc);"},
	{"pml_live_notify_msr", "replicated", "pml_live_notify_msr(next_msr);"},
	{"ns_m18_2337_history_note", "2337-history interlock", "return \"2337-history\";"},
};

static std::vector<std::string> calls_in(const std::string &raw)
{
	const std::string body = strip_comments_and_strings(raw);
	static const char *const keywords[] = {"if", "for", "while", "switch", "return", "sizeof"};
	std::vector<std::string> calls;
	for (size_t i = 0; i < body.size(); ) {
		const char c = body[i];
		if (!(isalpha((unsigned char)c) || c == '_')) { ++i; continue; }
		size_t j = i;
		while (j < body.size() && (isalnum((unsigned char)body[j]) || body[j] == '_' ||
		                           (body[j] == ':' && j + 1 < body.size() && body[j + 1] == ':')))
			j += body[j] == ':' ? 2 : 1;
		size_t k = j;
		while (k < body.size() && (body[k] == ' ' || body[k] == '\t' || body[k] == '\n')) ++k;
		/* f<T>(...) would hide a call from the '(' test; refuse templates outright. */
		CHECK(!(k < body.size() && body[k] == '<' && body.compare(k, 2, "<<") != 0 &&
		        body.compare(k, 2, "<=") != 0 && k + 1 < body.size() && isalpha((unsigned char)body[k + 1])));
		if (k < body.size() && body[k] == '(') {
			const std::string name = body.substr(i, j - i);
			bool kw = false;
			for (const char *w : keywords) kw = kw || name == w;
			if (!kw && std::find(calls.begin(), calls.end(), name) == calls.end())
				calls.push_back(name);
		}
		i = j;
	}
	return calls;
}

template <size_t N>
static void check_pinned(const std::string &exec, const std::vector<std::string> &calls,
                         const RfiHook (&table)[N], const char *where)
{
	for (const std::string &call : calls) {
		bool known = false;
		for (const RfiHook &h : table) known = known || call == h.name;
		if (!known)
			fprintf(stderr, "%s calls %s: classify it (replicate, check per rfi, or interlock) "
			        "before the rfi-latch fast path may skip it\n", where, call.c_str());
		CHECK(known);
	}
	for (const RfiHook &h : table) {
		const bool present = std::find(calls.begin(), calls.end(), std::string(h.name)) != calls.end();
		if (!present)
			fprintf(stderr, "%s table lists %s, which is no longer called there\n", where, h.name);
		CHECK(present);
		if (*h.witness) {
			if (exec.find(h.witness) == std::string::npos)
				fprintf(stderr, "witness for %s (%s) is gone: %s\n", h.name, h.why, h.witness);
			CHECK(exec.find(h.witness) != std::string::npos);
		}
	}
}

static size_t count_of(const std::string &hay, const std::string &needle)
{
	size_t n = 0;
	for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
	return n;
}

static void test_slow_path_hook_parity()
{
	const std::string exec = read_file("../kpx_cpu/src/cpu/ppc/ppc-execute.cpp");
	const size_t rfi_fn = exec.find("void powerpc_cpu::execute_rfi(uint32 opcode)");
	CHECK(rfi_fn != std::string::npos);
	const size_t from = exec.find("rfi_latch.slow_calls++;", rfi_fn);
	const size_t to = exec.find("\treturn;\n#endif", from);
	CHECK(from != std::string::npos && to != std::string::npos);
	const std::string slow = exec.substr(from, to - from);
	check_pinned(exec, calls_in(slow), kRfiSlowHooks, "rfi slow path");
	/* (#2210: the generic-member check for the retired closing-rfi core went with it.) */
	const std::string stripped = strip_comments_and_strings(slow);
	/* Classifying the generic name load must not admit an unrelated atomic read.
	 * Both paths observe DEC without interlocking the fast path; this pins the
	 * gate and the before/store/after order, not deeper observer behaviour. */
	CHECK(count_of(stripped, "load(") == 1);
	CHECK(count_of(stripped, "wp4_dec_frame::active.load(") == 1);
	const std::string fast = exec.substr(rfi_fn, from - rfi_fn);
	for (const std::string &path : {fast, slow}) {
		CHECK(count_of(path, "const uint64_t dec_token = wp4_dec_frame::active.load() ?") == 1);
		CHECK(count_of(path, "wp4_dec_frame::rfi_before_active(regs_ptr(),") == 1);
		CHECK(count_of(path, "if (dec_token) wp4_dec_frame::rfi_after_active(dec_token,regs_ptr());") == 1);
		const size_t before = path.find("wp4_dec_frame::rfi_before_active(regs_ptr(),");
		const size_t store = path.find(path == fast ? "pc() = next_pc;" : "pc() = new_pc;");
		const size_t after = path.find("wp4_dec_frame::rfi_after_active(dec_token,regs_ptr());");
		CHECK(before < store && store < after);
	}

	const size_t msr_fn = exec.find("void powerpc_cpu::set_msr_architectural(uint32 value, const char *caller)\n{");
	CHECK(msr_fn != std::string::npos);
	const size_t msr_open = exec.find('{', msr_fn);
	const size_t msr_end = exec.find("\n}\n", msr_open);
	check_pinned(exec, calls_in(exec.substr(msr_open, msr_end - msr_open)), kSetMsrHooks,
	             "set_msr_architectural");
}

int main()
{
	test_rfi_compute_matches_exc_rfi();
	test_seal_rejections_and_fast_eligibility();
	test_ipl_sync_and_swi_zero_check();
	test_invalidation_reset_and_blocked();
	test_stage6_one_page_seal_and_invalidation();
	test_pml_real_mode_page_identity();
	test_production_wiring();
	test_slow_path_hook_parity();
	printf("PASS test_ns_wp3_rfi_latch: %u checks\n", g_checks);
	return 0;
}
