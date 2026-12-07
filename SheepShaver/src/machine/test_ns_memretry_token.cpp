/* Unit tests for the #1621 Option 1 MemRetry DAR token (ns_memretry_token.h).
 * They pin the decision the interpreter classifier and the ijit scalar realm both take:
 *   - gate-off control: nothing is a candidate, whatever the access and token look like;
 *   - the leaf table: all 64 PCs, and neighbours / misaligned / out-of-range PCs are not leaves;
 *   - token set: only arena-PC DR=1 scalar DSIs set it; a nested leaf DSI does not; supersede;
 *   - token clear: the first arena instruction names same_pc / pc+4 / other and clears it;
 *   - routing: a leaf access routes only when its whole span is in the token page and the
 *     verdict was NATMEM_DIRECT; a KDP read (M3-band v1's 0fdfeecc from 00f15d34) with no
 *     matching token is NOT routed, with a token on another page is UNMATCHED;
 *   - precedence: live DBAT, then EDP redirect, then token;
 *   - bounded fallback: age and route cap expire the token, and expiry clears it;
 *   - the NS_MINI_M3 / NS_M3_BAND refusal predicate. */
#include "ns_memretry_token.h"

#include <cstdio>
#include <cstring>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static const uint32_t kArenaPc = 0x680a5080u;   /* W2a band DSI PC */
static const uint32_t kLeafPc = 0x00f15c90u;    /* mini-M3's forced leaf */
static const uint32_t kKdpLeafPc = 0x00f15d34u; /* M3-band v1 KDP reader */
static const uint32_t kDr1 = 0x00001030u;

static NsMrtQuery leaf_query(uint32_t pc, uint32_t ea, uint32_t width, uint64_t now)
{
	NsMrtQuery q = {};
	q.armed = true;
	q.shadow_published = true;
	q.pc = pc; q.msr = kDr1; q.ea = ea; q.width = width;
	q.verdict = NS_MRT_VERDICT_NATMEM_DIRECT;
	q.now_ms = now;
	return q;
}

static void test_leaf_table(void)
{
	unsigned n = 0;
	for (uint32_t pc = 0x00f15800u; pc < 0x00f16000u; ++pc)
		if (ns_mrt_leaf_pc(pc)) ++n;
	CHECK(n == 64);
	CHECK(ns_mrt_leaf_pc(0x00f158f8u) && ns_mrt_leaf_pc(0x00f15edcu));
	CHECK(ns_mrt_leaf_pc(kLeafPc) && ns_mrt_leaf_pc(kKdpLeafPc) && ns_mrt_leaf_pc(0x00f15d40u));
	CHECK(!ns_mrt_leaf_pc(0x00f158f4u) && !ns_mrt_leaf_pc(0x00f15ee0u));
	CHECK(!ns_mrt_leaf_pc(0x00f15c8cu));     /* not a load/store word */
	CHECK(!ns_mrt_leaf_pc(0x00f15c91u));     /* misaligned */
	CHECK(!ns_mrt_leaf_pc(0x00f14758u));     /* NK opcode fetch, not a leaf */
	CHECK(!ns_mrt_leaf_pc(0x503158f8u));     /* static ROM address, not the relocated copy */
	CHECK(!ns_mrt_leaf_pc(0));
}

static void test_token_set_and_clear(void)
{
	NsMrtToken t = {};
	/* A nested DSI from the leaf itself must not set or replace the token. */
	CHECK(ns_mrt_on_dsi(&t, kLeafPc, kDr1, 4, 0x0fc00200u, 10) == NS_MRT_SET_IGNORED_NOT_ARENA);
	CHECK(!t.live);
	CHECK(ns_mrt_on_dsi(&t, kArenaPc, 0x00001020u, 4, 0x0fc00200u, 10) == NS_MRT_SET_IGNORED_DR0);
	CHECK(ns_mrt_on_dsi(&t, kArenaPc, kDr1, 16, 0x0fc00200u, 10) == NS_MRT_SET_IGNORED_WIDTH);
	CHECK(ns_mrt_on_dsi(&t, kArenaPc, kDr1, 0, 0x0fc00200u, 10) == NS_MRT_SET_IGNORED_WIDTH);
	CHECK(!t.live);
	CHECK(ns_mrt_on_dsi(&t, kArenaPc, kDr1, 4, 0x0fc00234u, 10) == NS_MRT_SET_NEW);
	CHECK(t.live && t.page == 0x0fc00000u && t.dar == 0x0fc00234u && t.width == 4 &&
	      t.fault_pc == kArenaPc && t.set_ms == 10 && t.routes == 0);
	/* A nested leaf DSI while live leaves the token alone. */
	CHECK(ns_mrt_on_dsi(&t, kLeafPc, kDr1, 4, 0x0fc00234u, 11) == NS_MRT_SET_IGNORED_NOT_ARENA);
	CHECK(t.live && t.page == 0x0fc00000u);
	CHECK(ns_mrt_on_dsi(&t, 0x680a5560u, kDr1, 4, 0x0fffbd54u, 12) == NS_MRT_SET_SUPERSEDED);
	CHECK(t.page == 0x0fffb000u && t.fault_pc == 0x680a5560u);

	/* Clear: first arena instruction. */
	NsMrtToken c = t;
	CHECK(ns_mrt_on_arena_insn(&c, 0x680a5564u) == NS_MRT_RESUME_PC_PLUS4 && !c.live);
	CHECK(ns_mrt_on_arena_insn(&c, 0x680a5564u) == NS_MRT_RESUME_NONE);
	c = t; CHECK(ns_mrt_on_arena_insn(&c, 0x680a5560u) == NS_MRT_RESUME_SAME_PC && !c.live);
	c = t; CHECK(ns_mrt_on_arena_insn(&c, 0x6806d440u) == NS_MRT_RESUME_OTHER_PC && !c.live);
	NsMrtToken none = {};
	CHECK(ns_mrt_on_arena_insn(&none, 0x680a5564u) == NS_MRT_RESUME_NONE);
}

static void test_route_and_kdp(void)
{
	NsMrtToken t = {};
	/* KDP read from a leaf with NO token at all: not routed. */
	NsMrtQuery kdp = leaf_query(kKdpLeafPc, 0x0fdfeecc, 4, 20);
	CHECK(ns_mrt_decide(&t, &kdp) == NS_MRT_NO_TOKEN);

	CHECK(ns_mrt_on_dsi(&t, kArenaPc, kDr1, 4, 0x0fc00234u, 10) == NS_MRT_SET_NEW);
	/* KDP read from a leaf while a band token is live: page differs -> not routed. */
	CHECK(ns_mrt_decide(&t, &kdp) == NS_MRT_UNMATCHED);
	/* The guest retry: same page, whole span inside it. */
	NsMrtQuery q = leaf_query(kLeafPc, 0x0fc00234u, 4, 11);
	CHECK(ns_mrt_decide(&t, &q) == NS_MRT_ROUTE);
	q.ea = 0x0fc00000u; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_ROUTE);   /* first byte of page */
	q.ea = 0x0fc00ffcu; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_ROUTE);   /* last word of page */
	q.ea = 0x0fc00ffeu; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_STRADDLE);
	q.ea = 0x0fbffffeu; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_UNMATCHED); /* starts on the page below */
	q.ea = 0x0fc01000u; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_UNMATCHED);
	/* Width sweep at the page end: route <=> wholly inside. */
	for (uint32_t w = 1; w <= 8; ++w) {
		q.width = w; q.ea = 0x0fc01000u - w;
		CHECK(ns_mrt_decide(&t, &q) == NS_MRT_ROUTE);
		q.ea = 0x0fc01000u - w + 1u;
		CHECK(ns_mrt_decide(&t, &q) == (w == 1 ? NS_MRT_UNMATCHED : NS_MRT_STRADDLE));
	}
	q = leaf_query(kLeafPc, 0x0fc00234u, 4, 11);
	/* Verdicts other than NATMEM_DIRECT are matched but unchanged. */
	q.verdict = NS_MRT_VERDICT_CANONICAL_SLOW; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_MATCHED_ALREADY_SLOW);
	q.verdict = NS_MRT_VERDICT_OTHER; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_MATCHED_OTHER_REALM);
	CHECK(ns_mrt_matched(NS_MRT_ROUTE) && ns_mrt_matched(NS_MRT_MATCHED_ALREADY_SLOW));
	CHECK(!ns_mrt_matched(NS_MRT_MATCHED_OTHER_REALM) && !ns_mrt_matched(NS_MRT_UNMATCHED));
	q.verdict = NS_MRT_VERDICT_NATMEM_DIRECT;
	/* Not candidates: gate off (control), pre-publish, DR=0, wide, zero width, non-leaf PC,
	 * arena PC.  Each would otherwise route. */
	NsMrtQuery x = q; x.armed = false; CHECK(ns_mrt_decide(&t, &x) == NS_MRT_NOT_CANDIDATE);
	x = q; x.shadow_published = false; CHECK(ns_mrt_decide(&t, &x) == NS_MRT_NOT_CANDIDATE);
	x = q; x.msr = 0x00001020u; CHECK(ns_mrt_decide(&t, &x) == NS_MRT_NOT_CANDIDATE);
	x = q; x.width = 16; CHECK(ns_mrt_decide(&t, &x) == NS_MRT_NOT_CANDIDATE);
	x = q; x.width = 0; CHECK(ns_mrt_decide(&t, &x) == NS_MRT_NOT_CANDIDATE);
	x = q; x.pc = 0x00f15c8cu; CHECK(ns_mrt_decide(&t, &x) == NS_MRT_NOT_CANDIDATE);
	x = q; x.pc = kArenaPc; CHECK(ns_mrt_decide(&t, &x) == NS_MRT_NOT_CANDIDATE);
	/* Once the arena resumes, the same access is no longer routed. */
	NsMrtToken c = t;
	(void)ns_mrt_on_arena_insn(&c, kArenaPc + 4u);
	CHECK(ns_mrt_decide(&c, &q) == NS_MRT_NO_TOKEN);
}

static void test_precedence(void)
{
	NsMrtToken t = {};
	(void)ns_mrt_on_dsi(&t, kArenaPc, kDr1, 4, 0x68fff010u, 10);
	NsMrtQuery q = leaf_query(kLeafPc, 0x68fff010u, 4, 11);
	CHECK(ns_mrt_decide(&t, &q) == NS_MRT_ROUTE);
	q.edp_redirect = true;  CHECK(ns_mrt_decide(&t, &q) == NS_MRT_EXCLUDED_EDP);
	q.dbat_covered = true;  CHECK(ns_mrt_decide(&t, &q) == NS_MRT_EXCLUDED_DBAT);   /* DBAT first */
	q.edp_redirect = false; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_EXCLUDED_DBAT);
	/* Precedence holds even on an unmatched page: exclusion is reported, nothing routes. */
	q.ea = 0x0fdfeecc; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_EXCLUDED_DBAT);
	q.dbat_covered = false; CHECK(ns_mrt_decide(&t, &q) == NS_MRT_UNMATCHED);
}

static void test_fallback(void)
{
	NsMrtToken t = {};
	(void)ns_mrt_on_dsi(&t, kArenaPc, kDr1, 4, 0x0fc00234u, 100);
	NsMrtQuery q = leaf_query(kLeafPc, 0x0fc00234u, 4, 100 + NS_MRT_MAX_AGE_MS);
	CHECK(ns_mrt_decide(&t, &q) == NS_MRT_ROUTE);                       /* exactly at the bound */
	q.now_ms = 100 + NS_MRT_MAX_AGE_MS + 1;
	NsMrtDecision d = ns_mrt_decide(&t, &q);
	CHECK(d == NS_MRT_EXPIRED);
	CHECK(t.live);                                                     /* decide is pure */
	ns_mrt_apply(&t, d);
	CHECK(!t.live);
	CHECK(ns_mrt_decide(&t, &q) == NS_MRT_NO_TOKEN);
	/* Route cap. */
	(void)ns_mrt_on_dsi(&t, kArenaPc, kDr1, 4, 0x0fc00234u, 200);
	q.now_ms = 201;
	for (unsigned i = 0; i < NS_MRT_MAX_ROUTES; ++i) {
		d = ns_mrt_decide(&t, &q);
		CHECK(d == NS_MRT_ROUTE);
		ns_mrt_apply(&t, d);
	}
	CHECK(t.routes == NS_MRT_MAX_ROUTES);
	d = ns_mrt_decide(&t, &q);
	CHECK(d == NS_MRT_EXPIRED);
	ns_mrt_apply(&t, d);
	CHECK(!t.live);
	/* A new token resets the route count. */
	(void)ns_mrt_on_dsi(&t, kArenaPc, kDr1, 4, 0x0fc00234u, 300);
	CHECK(t.routes == 0);
	/* Non-route decisions do not advance the cap. */
	q.now_ms = 301; q.verdict = NS_MRT_VERDICT_CANONICAL_SLOW;
	ns_mrt_apply(&t, ns_mrt_decide(&t, &q));
	CHECK(t.routes == 0 && t.live);
}

static void test_refusal_predicate(void)
{
	CHECK(!ns_mrt_conflicting_env(NULL));
	CHECK(!ns_mrt_conflicting_env(""));
	CHECK(!ns_mrt_conflicting_env("0"));
	CHECK(ns_mrt_conflicting_env("1"));
	CHECK(ns_mrt_conflicting_env("yes"));
	CHECK(ns_mrt_decision_name(NS_MRT_ROUTE)[0] == 'r');
	CHECK(ns_mrt_decision_name(99)[0] == '?');
}

/* #1883: default-on arming.  The refusal survives only for an explicit =1; the default yields. */
static void test_arm_decide(void)
{
	const char *s = 0;
	CHECK(ns_mrt_arm_decide(0, false, &s) == NS_MRT_ARM_ROUTE && strcmp(s, "default") == 0);
	CHECK(ns_mrt_arm_decide("", false, &s) == NS_MRT_ARM_ROUTE && strcmp(s, "default") == 0);
	CHECK(ns_mrt_arm_decide("1", false, &s) == NS_MRT_ARM_ROUTE && strcmp(s, "env") == 0);
	CHECK(ns_mrt_arm_decide("0", false, &s) == NS_MRT_ARM_OFF && strcmp(s, "env") == 0);
	CHECK(ns_mrt_arm_decide("on", false, &s) == NS_MRT_ARM_ROUTE && strcmp(s, "default-unrecognised-env") == 0);
	CHECK(ns_mrt_arm_decide("1", true, &s) == NS_MRT_ARM_REFUSE);
	CHECK(ns_mrt_arm_decide(0, true, &s) == NS_MRT_ARM_YIELD);
	CHECK(ns_mrt_arm_decide("on", true, &s) == NS_MRT_ARM_YIELD);
	CHECK(ns_mrt_arm_decide("0", true, &s) == NS_MRT_ARM_OFF);
}

int main(void)
{
	test_arm_decide();
	test_leaf_table();
	test_token_set_and_clear();
	test_route_and_kdp();
	test_precedence();
	test_fallback();
	test_refusal_predicate();
	if (failures) {
		fprintf(stderr, "test_ns_memretry_token: %d FAILED\n", failures);
		return 1;
	}
	printf("test_ns_memretry_token: PASS\n");
	return 0;
}
