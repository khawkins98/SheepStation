/*
 *  ns_nk_memretry_q7.h - pure logic for the default-off [NK-MEMRETRY-Q7] census
 *  (NS_NK_MEMRETRY_CENSUS=1, #1621 design question Q7, #1970).
 *
 *  WHY (technical): #1621's Q7 comment names a mechanism for #1970's DSI storm on
 *  ROM 9.0.1 v02.27 x VM off: the NanoKernel's first-level DSI handler (00f132c0 /
 *  00f13460) retries the faulting access from a per-register MemRetry leaf with DR on,
 *  and the leaf is served flat, so the nested DSI that would reach 00f135a0 -> PutPTE
 *  never happens and the next vector access to the page faults again.  Confirming that
 *  needs DSIs partitioned by the PC that faulted, and the vector-register retry tables
 *  (00f17e20..00f1861f) lie OUTSIDE NS_MRT_LEAF (the scalar table), so the existing
 *  MemRetry token census would print a structural zero there.
 *  WHY (plain): "the guest took 500k faults" does not say whether the kernel's retry
 *  ever faulted.  This splits the faults by who took them.
 *
 *  The classifications are here, not in ppc-execute.cpp, because they are the parts
 *  that can be wrong silently (an alias never matched, a table edge off by one entry, a
 *  refault bin that swallows the count we care about).  src/machine/test_ns_nk_memretry_q7.cpp
 *  tests them.
 *
 *  Address facts (VERIFIED by capstone on the decompressed v02.27 ROM, dumps/rom901.bin,
 *  base 0x50000000; the NK runs relocated at physical = ROM - 0x4f400000):
 *    - lvx  vN,0,r23 ; b 00f1591c   at 00f17e20..00f17f1c (32 entries)
 *    - stvx vN,0,r23 ; b 00f1591c   at 00f18220..00f1831c (32 entries)
 *    - lvebx/lvehx/lvewx, stvebx/stvehx/stvewx tables fill the rest up to 00f1861c;
 *      00f18620 is the first word past the vector tables (b 00f272e0).
 *    - the scalar table is NS_MRT_LEAF [00f158f8, 00f15edc] (ns_memretry_token.h).
 *    - 00f135a0 is the nested MemRetry DSI handler; 00f13768 its "no PTE" branch;
 *      00f14c20 the paging/PutPTE routine it calls; 00f13548 the common completion tail;
 *      00f1591c the `li r0,-3; sc` that every lvx/stvx leaf branches to.
 *
 *  DOES NOT: read guest state, decide policy, know whether the census is armed, or
 *  prove that a leaf RETIRED (a block entry is an entry, not a retirement).
 */
#ifndef NS_NK_MEMRETRY_Q7_H
#define NS_NK_MEMRETRY_Q7_H

#include <cstdint>

enum {
	NS_Q7_FIRST_LEVEL_VEC = 0,   /* the two #1225 C4 native copy sites */
	NS_Q7_VEC_LEAF = 1,          /* the NK vector-register MemRetry tables */
	NS_Q7_SCALAR_LEAF = 2,       /* NS_MRT_LEAF, the scalar MemRetry table */
	NS_Q7_OTHER = 3,
	NS_Q7_BUCKETS = 4
};

/* Relocated NK physical form of a ROM-address PC.  The NK executes relocated
 * (00f1xxxx) with IR=0; the same code is also addressable at its ROM image address
 * (5031xxxx), which is how vector_unavailable.h pins 0x50318230 (= 00f18230).  Both
 * forms must classify alike, or a lane that reports one form would read zero. */
enum : uint32_t { NS_Q7_RELOC_DELTA = 0x4f400000u };
static inline uint32_t ns_q7_nk_form(uint32_t pc)
{
	if (pc >= 0x50300000u && pc < 0x50400000u)
		return pc - (uint32_t)NS_Q7_RELOC_DELTA;
	return pc;
}

enum : uint32_t {
	NS_Q7_VEC_LEAF_LO = 0x00f17e20u,
	NS_Q7_VEC_LEAF_END = 0x00f18620u,      /* exclusive */
	NS_Q7_SCALAR_LEAF_LO = 0x00f158f8u,
	NS_Q7_SCALAR_LEAF_HI = 0x00f15edcu     /* inclusive, == NS_MRT_LEAF_HI */
};

static inline bool ns_q7_is_vec_leaf(uint32_t pc)
{
	const uint32_t p = ns_q7_nk_form(pc);
	return p >= NS_Q7_VEC_LEAF_LO && p < NS_Q7_VEC_LEAF_END;
}

static inline bool ns_q7_is_scalar_leaf(uint32_t pc)
{
	const uint32_t p = ns_q7_nk_form(pc);
	return p >= NS_Q7_SCALAR_LEAF_LO && p <= NS_Q7_SCALAR_LEAF_HI;
}

/* The first-level sites are keyed on their exact executed PCs (MSR[IR]=1, ROM address),
 * as #1970's histogram recorded them.  Any other alias falls to OTHER, which the census
 * prints by distinct PC, so a missed alias is visible rather than silently absent. */
static inline unsigned ns_q7_dsi_bucket(uint32_t fault_pc)
{
	if (fault_pc == 0x500f50f4u || fault_pc == 0x500f5108u)
		return NS_Q7_FIRST_LEVEL_VEC;
	if (ns_q7_is_vec_leaf(fault_pc))
		return NS_Q7_VEC_LEAF;
	if (ns_q7_is_scalar_leaf(fault_pc))
		return NS_Q7_SCALAR_LEAF;
	return NS_Q7_OTHER;
}

/* Execution landmarks counted at block/instruction entry, per lane. */
enum {
	NS_Q7_LM_DSI_H1 = 0,       /* 00f132c0 first-level DSI handler */
	NS_Q7_LM_DSI_H2,           /* 00f13460 DSISR-decoded first-level variant */
	NS_Q7_LM_NESTED,           /* 00f135a0 nested MemRetry DSI handler */
	NS_Q7_LM_NESTED_NOPTE,     /* 00f13768 its no-PTE branch target */
	NS_Q7_LM_PUTPTE,           /* 00f14c20 paging / PutPTE routine */
	NS_Q7_LM_TAIL,             /* 00f13548 MemRetry completion tail */
	NS_Q7_LM_SC,               /* 00f1591c li r0,-3 ; sc (every lvx/stvx leaf ends here) */
	NS_Q7_LM_VEC_LEAF,         /* any PC in the vector tables */
	NS_Q7_LM_SCALAR_LEAF,      /* any PC in NS_MRT_LEAF */
	NS_Q7_LM_COUNT
};

static inline int ns_q7_landmark(uint32_t pc)
{
	const uint32_t p = ns_q7_nk_form(pc);
	/* Cheap reject: every landmark is in [00f13000, 00f19000). */
	if (p - 0x00f13000u >= 0x6000u)
		return -1;
	switch (p) {
	case 0x00f132c0u: return NS_Q7_LM_DSI_H1;
	case 0x00f13460u: return NS_Q7_LM_DSI_H2;
	case 0x00f135a0u: return NS_Q7_LM_NESTED;
	case 0x00f13768u: return NS_Q7_LM_NESTED_NOPTE;
	case 0x00f14c20u: return NS_Q7_LM_PUTPTE;
	case 0x00f13548u: return NS_Q7_LM_TAIL;
	case 0x00f1591cu: return NS_Q7_LM_SC;
	default: break;
	}
	if (ns_q7_is_vec_leaf(p))
		return NS_Q7_LM_VEC_LEAF;
	if (ns_q7_is_scalar_leaf(p))
		return NS_Q7_LM_SCALAR_LEAF;
	return -1;
}

/* Per-page refault bins.  256 is the number of 16-byte vector accesses in a 4 KiB page,
 * so a page whose every vector access faulted lands in [256,1023]; a faithful
 * one-fault-per-page regime lands in bin 0. */
enum { NS_Q7_REFAULT_BINS = 6 };
static inline unsigned ns_q7_refault_bin(uint32_t n)
{
	if (n <= 1u) return 0;          /* exactly 1 (0 is never binned) */
	if (n == 2u) return 1;
	if (n < 16u) return 2;          /* 3..15 */
	if (n < 256u) return 3;         /* 16..255 */
	if (n < 1024u) return 4;        /* 256..1023 */
	return 5;                       /* >= 1024 */
}

/* The pre-registered validity rule: both positive controls must be non-zero in the
 * window, otherwise nothing about nested DSIs is readable. */
enum { NS_Q7_NON_MEASUREMENT = 0, NS_Q7_NESTED_ZERO = 1, NS_Q7_NESTED_NONZERO = 2 };
static inline unsigned ns_q7_verdict(uint64_t first_level_vec, uint64_t vec_leaf_exec,
                                     uint64_t nested_vec_leaf)
{
	if (first_level_vec == 0 || vec_leaf_exec == 0)
		return NS_Q7_NON_MEASUREMENT;
	return nested_vec_leaf ? NS_Q7_NESTED_NONZERO : NS_Q7_NESTED_ZERO;
}

#endif /* NS_NK_MEMRETRY_Q7_H */
