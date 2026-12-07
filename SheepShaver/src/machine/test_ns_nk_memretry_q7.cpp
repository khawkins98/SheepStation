/*
 *  test_ns_nk_memretry_q7.cpp -- [NK-MEMRETRY-Q7] PC buckets, landmarks, refault bins
 *  and the validity rule (#1621 Q7, #1970).
 *  ZERO RULE: every "not in this bucket" case is paired with a positive case on the
 *  same edge, so a classifier that answers one bucket by construction fails; the
 *  verdict's NON-MEASUREMENT cases are paired with a readable zero and a readable
 *  non-zero on the same counts.
 */
#include <stdio.h>
#include <assert.h>
#include "ns_nk_memretry_q7.h"

static int checks = 0;
#define CHECK(x) do { assert(x); ++checks; } while (0)

int main(void)
{
	/* First-level sites: exact words only. */
	CHECK(ns_q7_dsi_bucket(0x500f50f4u) == NS_Q7_FIRST_LEVEL_VEC);
	CHECK(ns_q7_dsi_bucket(0x500f5108u) == NS_Q7_FIRST_LEVEL_VEC);
	CHECK(ns_q7_dsi_bucket(0x500f50f8u) == NS_Q7_OTHER);
	CHECK(ns_q7_dsi_bucket(0x00cf50f4u) == NS_Q7_OTHER);   /* a different alias is OTHER, visibly */

	/* Vector tables, both edges, both address forms. */
	CHECK(ns_q7_dsi_bucket(0x00f17e20u) == NS_Q7_VEC_LEAF);       /* lvx v0 */
	CHECK(ns_q7_dsi_bucket(0x00f17e1cu) == NS_Q7_OTHER);          /* the nop before it */
	CHECK(ns_q7_dsi_bucket(0x00f18220u) == NS_Q7_VEC_LEAF);       /* stvx v0 */
	CHECK(ns_q7_dsi_bucket(0x00f18618u) == NS_Q7_VEC_LEAF);       /* stvewx v31 */
	CHECK(ns_q7_dsi_bucket(0x00f18620u) == NS_Q7_OTHER);          /* first word past */
	CHECK(ns_q7_dsi_bucket(0x50317e20u) == NS_Q7_VEC_LEAF);       /* ROM alias of lvx v0 */
	CHECK(ns_q7_dsi_bucket(0x50318230u) == NS_Q7_VEC_LEAF);       /* the vector_unavailable.h pin */
	CHECK(ns_q7_dsi_bucket(0x50318620u) == NS_Q7_OTHER);

	/* Scalar table == NS_MRT_LEAF, inclusive high edge. */
	CHECK(ns_q7_dsi_bucket(0x00f158f8u) == NS_Q7_SCALAR_LEAF);
	CHECK(ns_q7_dsi_bucket(0x00f158f4u) == NS_Q7_OTHER);
	CHECK(ns_q7_dsi_bucket(0x00f15edcu) == NS_Q7_SCALAR_LEAF);
	CHECK(ns_q7_dsi_bucket(0x00f15ee0u) == NS_Q7_OTHER);
	CHECK(ns_q7_dsi_bucket(0x50315d34u) == NS_Q7_SCALAR_LEAF);    /* alias of the known load leaf */
	/* Vector and scalar tables are disjoint: a vector leaf is never scalar. */
	CHECK(!ns_q7_is_scalar_leaf(0x00f17e20u) && ns_q7_is_vec_leaf(0x00f17e20u));
	CHECK(!ns_q7_is_vec_leaf(0x00f15d34u) && ns_q7_is_scalar_leaf(0x00f15d34u));

	/* Alias mapping only applies to the 5030xxxx-503fxxxx ROM window. */
	CHECK(ns_q7_nk_form(0x503132c0u) == 0x00f132c0u);
	CHECK(ns_q7_nk_form(0x500f50f4u) == 0x500f50f4u);
	CHECK(ns_q7_nk_form(0x50400000u) == 0x50400000u);

	/* Landmarks, both forms; the exact PCs win over the table ranges they sit in. */
	CHECK(ns_q7_landmark(0x00f132c0u) == NS_Q7_LM_DSI_H1);
	CHECK(ns_q7_landmark(0x503132c0u) == NS_Q7_LM_DSI_H1);
	CHECK(ns_q7_landmark(0x00f13460u) == NS_Q7_LM_DSI_H2);
	CHECK(ns_q7_landmark(0x00f135a0u) == NS_Q7_LM_NESTED);
	CHECK(ns_q7_landmark(0x00f135a4u) == -1);
	CHECK(ns_q7_landmark(0x00f13768u) == NS_Q7_LM_NESTED_NOPTE);
	CHECK(ns_q7_landmark(0x00f14c20u) == NS_Q7_LM_PUTPTE);
	CHECK(ns_q7_landmark(0x50314c20u) == NS_Q7_LM_PUTPTE);
	CHECK(ns_q7_landmark(0x00f13548u) == NS_Q7_LM_TAIL);
	CHECK(ns_q7_landmark(0x00f1591cu) == NS_Q7_LM_SC);            /* inside NS_MRT_LEAF, exact wins */
	CHECK(ns_q7_landmark(0x00f15918u) == NS_Q7_LM_SCALAR_LEAF);
	CHECK(ns_q7_landmark(0x00f17f18u) == NS_Q7_LM_VEC_LEAF);      /* lvx v31 */
	CHECK(ns_q7_landmark(0x50318318u) == NS_Q7_LM_VEC_LEAF);      /* stvx v31, ROM form */
	CHECK(ns_q7_landmark(0x00f18620u) == -1);
	CHECK(ns_q7_landmark(0x00f12fffu) == -1);
	CHECK(ns_q7_landmark(0x00f19000u) == -1);
	CHECK(ns_q7_landmark(0x68000000u) == -1);
	CHECK(ns_q7_landmark(0x00000000u) == -1);

	/* Refault bins: the storm's "every access faulted" regime (256 per page) and the
	 * faithful one-per-page regime must land in different bins. */
	CHECK(ns_q7_refault_bin(1) == 0);
	CHECK(ns_q7_refault_bin(2) == 1);
	CHECK(ns_q7_refault_bin(3) == 2);
	CHECK(ns_q7_refault_bin(15) == 2);
	CHECK(ns_q7_refault_bin(16) == 3);
	CHECK(ns_q7_refault_bin(255) == 3);
	CHECK(ns_q7_refault_bin(256) == 4);
	CHECK(ns_q7_refault_bin(1023) == 4);
	CHECK(ns_q7_refault_bin(1024) == 5);
	CHECK(ns_q7_refault_bin(0xffffffffu) == 5);

	/* Validity: either control at zero is a NON-MEASUREMENT, whatever the nested count. */
	CHECK(ns_q7_verdict(0, 5, 0) == NS_Q7_NON_MEASUREMENT);
	CHECK(ns_q7_verdict(5, 0, 0) == NS_Q7_NON_MEASUREMENT);
	CHECK(ns_q7_verdict(0, 5, 3) == NS_Q7_NON_MEASUREMENT);
	CHECK(ns_q7_verdict(5, 5, 0) == NS_Q7_NESTED_ZERO);
	CHECK(ns_q7_verdict(5, 5, 1) == NS_Q7_NESTED_NONZERO);

	printf("test_ns_nk_memretry_q7: PASS (%d checks)\n", checks);
	return 0;
}
