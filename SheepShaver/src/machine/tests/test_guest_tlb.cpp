/*
 *  test_guest_tlb.cpp - unit tests for the #1621 S2 software TLB core (guest_tlb.cpp).
 *  Standalone: links guest_tlb.cpp and paged_mmu.cpp only.
 *
 *  Expected values are written from the PowerPC 6xx architecture (BAT/PTE layout, R/C
 *  rules, DSISR/SRR1 bits), not read back from the implementation.  Translation itself
 *  is paged_mmu.cpp's, which test_paged_mmu covers against an independent oracle; these
 *  rows test what the TLB adds: caching, R/C side effects, fault mapping, invalidation,
 *  apertures and the HLE resolver's ordering.
 */
#include "guest_tlb.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

// ---------------------------------------------------------------------------
// Synthetic guest physical memory (logical 32-bit words) holding the HTAB.
// ---------------------------------------------------------------------------
#define PMEM_BYTES 0x100000u
static uint32_t pmem[PMEM_BYTES / 4];

static const uint32_t kSdr1 = 0x00010000u;   /* HTABORG 0x10000, HTABMASK 0 (64 KiB) */

struct ctx {
	unsigned reads;
	unsigned cas_calls;
	unsigned page_list_calls;
	/* CAS behaviour: lose the next `lose` attempts; when `swap_rpn` is set the first lost
	 * attempt also rewrites the PTE to that RPN, modelling a concurrent remap. */
	unsigned lose;
	bool lose_forever;
	uint32_t swap_rpn;
	/* Optional scripted word replacement on the next lost CAS (models concurrent
	 * FlatPageList eviction/WP/remap between read and CAS). */
	bool lose_replace_active;
	uint32_t lose_replace_word;
	/* Page list: resident frame per logical page, or 0xffffffff for nonresident. */
	uint32_t page_list_ea_page;
	uint32_t page_list_frame;
	bool page_list_fail;
	bool page_list_wp;
	/* FlatPageList geometry for guest_tlb_resolve_effective_flat tests. */
	guest_tlb_flat_page_list_t flat_list;
	bool flat_info_fail;
	/* Fail the CAS without reporting the current word (a backend failure). */
	bool cas_backend_fail;
};

static bool read_be32(void *opaque, uint32_t pa, uint32_t *out)
{
	ctx *c = (ctx *)opaque;
	if (c)
		c->reads++;
	if (!out || pa > PMEM_BYTES - 4u)
		return false;
	*out = pmem[pa / 4];
	return true;
}

static bool cas_be32(void *opaque, uint32_t pa, uint32_t expected, uint32_t desired,
                     uint32_t *out_current)
{
	ctx *c = (ctx *)opaque;
	c->cas_calls++;
	if (pa > PMEM_BYTES - 4u || c->cas_backend_fail)
		return false;
	if (c->lose_forever || c->lose) {
		if (c->lose)
			c->lose--;
		uint32_t w;
		if (c->lose_replace_active) {
			w = c->lose_replace_word;
			c->lose_replace_active = false;
		} else {
			/* Someone else changed the word: flip R so it differs from `expected`, and
			 * optionally move the page. */
			w = pmem[pa / 4] ^ 0x00000100u;
			if (c->swap_rpn) {
				w = (c->swap_rpn << 12) | (w & 0xfffu);
				c->swap_rpn = 0;
			}
		}
		pmem[pa / 4] = w;
		*out_current = w;
		return false;
	}
	*out_current = pmem[pa / 4];
	if (pmem[pa / 4] != expected)
		return false;
	pmem[pa / 4] = desired;
	return true;
}

static guest_tlb_page_list_status_t page_list(void *opaque, uint32_t ea, uint32_t *frame,
                                              bool *writable)
{
	ctx *c = (ctx *)opaque;
	c->page_list_calls++;
	if (c->page_list_fail)
		return GUEST_TLB_PAGE_LIST_FAILURE;
	if ((ea & 0xfffff000u) != c->page_list_ea_page || c->page_list_frame == 0xffffffffu)
		return GUEST_TLB_PAGE_LIST_NONRESIDENT;
	*frame = c->page_list_frame;
	*writable = !c->page_list_wp;
	return GUEST_TLB_PAGE_LIST_RESIDENT;
}

static uint32_t pteg_base(uint32_t vsid, uint32_t page_index, bool secondary)
{
	uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	if (secondary)
		hash = ~hash & 0x7ffffu;
	const uint32_t htaborg = kSdr1 & 0xffff0000u;
	return (htaborg & 0xfe000000u) |
	       ((((htaborg & 0x01ff0000u) >> 16) | ((hash >> 10) & (kSdr1 & 0x1ffu))) << 16) |
	       ((hash & 0x3ffu) << 6);
}

/* Returns the PA of pte1.  Takes the first free (V=0) or same-page slot of the primary
 * PTEG: with a 64 KiB HTAB unrelated fixtures can share a PTEG, and silently overwriting
 * slot 0 would make one row's failure look like the TLB's. */
static uint32_t install_pte(uint32_t vsid, uint32_t ea, uint32_t rpn, uint32_t attrs)
{
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t pte0 = 0x80000000u | (vsid << 7) | ((page_index >> 10) & 0x3fu);
	uint32_t base = pteg_base(vsid, page_index, false);
	unsigned slot = 0;
	while (slot < 8 && (pmem[base / 4] & 0x80000000u) && pmem[base / 4] != pte0) {
		base += 8;
		++slot;
	}
	assert(slot < 8);
	pmem[base / 4] = pte0;
	pmem[base / 4 + 1] = (rpn << 12) | (attrs & 0x3ffu);
	return base + 4;
}

static void reset(paged_mmu_arch_state_t *st, uint32_t msr)
{
	memset(pmem, 0, sizeof(pmem));
	memset(st, 0, sizeof(*st));
	st->sdr1 = kSdr1;
	st->msr = msr;
	for (unsigned i = 0; i < 16; ++i)
		st->sr[i] = 0x100u + i;   /* VSID 0x100+n, Ks=Kp=0, N=0 */
}

/* DBAT pair n: block `bl` (128 KiB << bl_shift units), Vs, PP. */
static void set_dbat(paged_mmu_arch_state_t *st, unsigned n, uint32_t ea, uint32_t pa,
                     uint32_t bl, uint32_t valid, uint32_t pp)
{
	st->bat[8 + n * 2] = (ea & 0xfffe0000u) | (bl << 2) | valid;
	st->bat[8 + n * 2 + 1] = (pa & 0xfffe0000u) | pp;
}

static void set_ibat(paged_mmu_arch_state_t *st, unsigned n, uint32_t ea, uint32_t pa,
                     uint32_t bl, uint32_t valid, uint32_t pp)
{
	st->bat[n * 2] = (ea & 0xfffe0000u) | (bl << 2) | valid;
	st->bat[n * 2 + 1] = (pa & 0xfffe0000u) | pp;
}

static guest_tlb_t tlb;   /* large; keep off the stack */

static guest_tlb_fill_result_t fill(guest_tlb_kind_t k, const paged_mmu_arch_state_t *st,
                                    uint32_t ea, ctx *c)
{
	guest_tlb_fill_result_t r;
	guest_tlb_fill_status_t s = guest_tlb_fill(&tlb, k, st, ea, read_be32, cas_be32, c, &r);
	CHECK(s == r.status);
	return r;
}

static bool hit(guest_tlb_kind_t k, uint32_t ea, bool pr, uint32_t *pa)
{
	return guest_tlb_lookup(&tlb, k, ea, pr, pa);
}

static void test_real_mode_is_not_cached(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0);
	guest_tlb_init(&tlb);
	guest_tlb_fill_result_t r = fill(GUEST_TLB_READ, &st, 0x00123456u, &c);
	CHECK(r.status == GUEST_TLB_FILL_REAL && r.pa == 0x00123456u);
	r = fill(GUEST_TLB_FETCH, &st, 0x00200000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_REAL);
	uint32_t pa;
	CHECK(!hit(GUEST_TLB_READ, 0x00123456u, false, &pa));
	CHECK(!hit(GUEST_TLB_FETCH, 0x00200000u, false, &pa));
	CHECK(c.reads == 0);
}

static void test_dbat_fill_and_hit(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	/* The live VM-off DBAT1 from #2288: EA 68000000 -> PA 00f00000, 1 MiB (BL=0x7). */
	set_dbat(&st, 1, 0x68000000u, 0x00f00000u, 0x7u, 0x2u, 0x2u);
	guest_tlb_init(&tlb);
	guest_tlb_fill_result_t r = fill(GUEST_TLB_WRITE, &st, 0x6806d444u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00f6d444u &&
	      r.route == GUEST_TLB_ROUTE_BAT && !r.rc_written);
	uint32_t pa = 0;
	CHECK(hit(GUEST_TLB_WRITE, 0x6806dffcu, false, &pa) && pa == 0x00f6dffcu);
	CHECK(hit(GUEST_TLB_READ, 0x6806d000u, false, &pa) && pa == 0x00f6d000u);
	CHECK(!hit(GUEST_TLB_WRITE, 0x6806e000u, false, &pa));   /* next page not filled */
	CHECK(c.cas_calls == 0);                                  /* BATs have no R/C */
	/* Vs only: a problem-state access neither hits the supervisor entry nor uses the BAT. */
	CHECK(!hit(GUEST_TLB_READ, 0x6806d000u, true, &pa));
	st.msr |= 0x4000u;
	r = fill(GUEST_TLB_READ, &st, 0x6806d000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x40000000u);
}

static void test_dbat_read_only(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	set_dbat(&st, 0, 0xffc00000u, 0x00c00000u, 0x1fu, 0x2u, 0x1u);   /* 4 MiB, PP=01 RO */
	guest_tlb_init(&tlb);
	guest_tlb_fill_result_t r = fill(GUEST_TLB_READ, &st, 0xffc10004u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00c10004u);
	r = fill(GUEST_TLB_WRITE, &st, 0xffc10004u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x0a000000u);
	uint32_t pa;
	CHECK(!hit(GUEST_TLB_WRITE, 0xffc10004u, false, &pa));
}

static void test_pte_rc_rules(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	const uint32_t ea = 0x00305678u;
	const uint32_t pte1_pa = install_pte(0x100u, ea, 0x00309u, 0x2u /* PP=10 */);
	guest_tlb_init(&tlb);

	/* Read fill sets R only and installs only the read entry. */
	guest_tlb_fill_result_t r = fill(GUEST_TLB_READ, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00309678u && r.rc_written &&
	      r.route == GUEST_TLB_ROUTE_PTE);
	CHECK((pmem[pte1_pa / 4] & 0x180u) == 0x100u);
	uint32_t pa;
	CHECK(hit(GUEST_TLB_READ, ea, false, &pa) && pa == 0x00309678u);
	CHECK(!hit(GUEST_TLB_WRITE, ea, false, &pa));   /* first store must miss to set C */

	/* Write fill sets C and installs both. */
	r = fill(GUEST_TLB_WRITE, &st, ea + 4u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.rc_written);
	CHECK((pmem[pte1_pa / 4] & 0x180u) == 0x180u);
	CHECK(hit(GUEST_TLB_WRITE, ea, false, &pa) && pa == 0x00309678u);

	/* A store as the FIRST touch of a page seeds the read entry too (C set implies R). */
	const uint32_t ea2 = 0x00315000u;
	install_pte(0x100u, ea2, 0x0031au, 0x2u);
	r = fill(GUEST_TLB_WRITE, &st, ea2, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.rc_written);
	CHECK(hit(GUEST_TLB_READ, ea2 + 8u, false, &pa) && pa == 0x0031a008u);

	/* Already R|C: no CAS at all. */
	const unsigned before = c.cas_calls;
	guest_tlb_flush_all(&tlb);
	r = fill(GUEST_TLB_WRITE, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && !r.rc_written && c.cas_calls == before);
}

static void test_pte_protection_and_keys(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	const uint32_t ea = 0x00400000u;
	install_pte(0x100u, ea, 0x00777u, 0x1u /* PP=01 */);
	st.sr[0] |= 0x40000000u;   /* Ks=1: supervisor uses key 1; PP=01 is read-only */
	guest_tlb_init(&tlb);
	guest_tlb_fill_result_t r = fill(GUEST_TLB_WRITE, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x0a000000u);
	/* MPC7400UM Table 5-8, as our canonical lanes do: a PTE-owned protection fault sets R,
	 * never C. */
	CHECK(c.cas_calls == 1 && r.rc_written);
	CHECK((pmem[pteg_base(0x100u, (ea >> 12) & 0xffffu, false) / 4 + 1] & 0x180u) == 0x100u);
	r = fill(GUEST_TLB_READ, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00777000u);
	/* Same page, key 0 (Ks cleared): PP=01 now permits the store. */
	st.sr[0] &= ~0x40000000u;
	guest_tlb_flush_all(&tlb);   /* mtsr flushes */
	r = fill(GUEST_TLB_WRITE, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK);
}

/* #2288: the guest's free-block split stores to EA 0x00f0084c under DBAT0/DBAT1 with no
 * PTE.  Today that store is served flat into the NK window; the TLB must answer "DSI". */
static void test_i2288_unmapped_store_is_a_dsi(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	set_dbat(&st, 0, 0xffc00000u, 0x00c00000u, 0x1fu, 0x2u, 0x1u);
	set_dbat(&st, 1, 0x68000000u, 0x00f00000u, 0x7u, 0x2u, 0x2u);
	guest_tlb_init(&tlb);
	guest_tlb_fill_result_t r = fill(GUEST_TLB_WRITE, &st, 0x00f0084cu, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x42000000u);
	uint32_t pa;
	CHECK(!hit(GUEST_TLB_WRITE, 0x00f0084cu, false, &pa));
	CHECK(!hit(GUEST_TLB_READ, 0x00f0084cu, false, &pa));
	CHECK(tlb.stats.faults[GUEST_TLB_WRITE] == 1);
}

static void test_problem_state_is_in_the_tag(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	install_pte(0x100u, 0x00500000u, 0x00500u, 0x2u);
	guest_tlb_init(&tlb);
	CHECK(fill(GUEST_TLB_READ, &st, 0x00500000u, &c).status == GUEST_TLB_FILL_OK);
	uint32_t pa;
	CHECK(hit(GUEST_TLB_READ, 0x00500010u, false, &pa));
	CHECK(!hit(GUEST_TLB_READ, 0x00500010u, true, &pa));
}

static void test_cas_lost_rewalks(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	const uint32_t ea = 0x00600000u;
	install_pte(0x100u, ea, 0x00601u, 0x2u);
	guest_tlb_init(&tlb);
	/* The first CAS loses to a concurrent remap to RPN 0x00888; the fill must re-walk and
	 * install the NEW frame, not the one it walked first. */
	c.lose = 1;
	c.swap_rpn = 0x00888u;
	guest_tlb_fill_result_t r = fill(GUEST_TLB_READ, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00888000u);
	CHECK(tlb.stats.rc_retries == 1);
	/* A PTE that never settles: bounded, reported as a backend failure, nothing cached. */
	guest_tlb_flush_all(&tlb);
	install_pte(0x100u, ea, 0x00601u, 0x2u);
	c.lose_forever = true;
	unsigned before = c.cas_calls;
	r = fill(GUEST_TLB_WRITE, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_BACKEND_FAILURE);
	CHECK(c.cas_calls - before == 5);   /* one walk plus four bounded re-walks */
	c.lose_forever = false;
	/* A CAS that fails without reporting a changed word is a backend failure, not a race:
	 * no retry, and rc_retries is not inflated. */
	guest_tlb_flush_all(&tlb);
	install_pte(0x100u, ea, 0x00601u, 0x2u);
	c.cas_backend_fail = true;
	before = c.cas_calls;
	const uint64_t retries = tlb.stats.rc_retries;
	r = fill(GUEST_TLB_READ, &st, ea, &c);
	CHECK(r.status == GUEST_TLB_FILL_BACKEND_FAILURE && c.cas_calls - before == 1);
	CHECK(tlb.stats.rc_retries == retries);
	c.cas_backend_fail = false;
	uint32_t pa;
	CHECK(!hit(GUEST_TLB_WRITE, ea, false, &pa) && !hit(GUEST_TLB_READ, ea, false, &pa));
	/* No CAS callback: a PTE that needs R cannot be honoured. */
	guest_tlb_flush_all(&tlb);
	install_pte(0x100u, ea, 0x00601u, 0x2u);
	guest_tlb_fill_result_t r2;
	CHECK(guest_tlb_fill(&tlb, GUEST_TLB_READ, &st, ea, read_be32, 0, &c, &r2) ==
	      GUEST_TLB_FILL_BACKEND_FAILURE);
}

static void test_invalidation(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	/* Same page index (EA[4:19] = 0x0005) in two segments, plus an unrelated page. */
	install_pte(0x101u, 0x10005000u, 0x00a05u, 0x182u);
	install_pte(0x102u, 0x20009000u, 0x00b06u, 0x182u);   /* PTEG differs from the first */
	guest_tlb_init(&tlb);
	CHECK(fill(GUEST_TLB_READ, &st, 0x10005000u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_READ, &st, 0x20009000u, &c).status == GUEST_TLB_FILL_OK);
	uint32_t pa;
	/* tlbie names the page index across all segments: an EA in a third segment clears it. */
	CHECK(fill(GUEST_TLB_WRITE, &st, 0x10005000u, &c).status == GUEST_TLB_FILL_OK);
	st.msr = 0x30u;
	CHECK(fill(GUEST_TLB_FETCH, &st, 0x10005000u, &c).status == GUEST_TLB_FILL_OK);
	st.msr = 0x10u;
	guest_tlb_invalidate_page(&tlb, 0x30005abcu);
	CHECK(!hit(GUEST_TLB_READ, 0x10005000u, false, &pa));
	CHECK(!hit(GUEST_TLB_WRITE, 0x10005000u, false, &pa));
	CHECK(!hit(GUEST_TLB_FETCH, 0x10005000u, false, &pa));
	CHECK(hit(GUEST_TLB_READ, 0x20009000u, false, &pa) && pa == 0x00b06000u);
	guest_tlb_flush_all(&tlb);
	CHECK(!hit(GUEST_TLB_READ, 0x20009000u, false, &pa));
	CHECK(tlb.stats.page_invalidations == 1 && tlb.stats.flushes == 1);
}

static void test_direct_mapped_eviction_has_no_false_hit(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	const uint32_t stride = GUEST_TLB_ENTRIES * 0x1000u;  /* 16 MiB: same set, distinct tags */
	const uint32_t eas[5] = {
		0x00007000u + 0u * stride,
		0x00007000u + 1u * stride,
		0x00007000u + 2u * stride,
		0x00007000u + 3u * stride,
		0x00007000u + 4u * stride,
	};
	const uint32_t rpns[5] = { 0x00111u, 0x00222u, 0x00333u, 0x00444u, 0x00555u };
	for (unsigned i = 0; i < 5u; ++i)
		install_pte(0x100u, eas[i], rpns[i], 0x182u);

	/* 1) Default 4-way set-associative data C-TLB: 4 16 MiB-aliased pages coexist with 0 evicts. */
	guest_tlb_init(&tlb);
	for (unsigned i = 0; i < GUEST_TLB_DATA_WAYS; ++i)
		CHECK(fill(GUEST_TLB_READ, &st, eas[i], &c).status == GUEST_TLB_FILL_OK);
	CHECK(tlb.stats.data_evicts[GUEST_TLB_READ] == 0u);
	uint32_t pa = 0;
	for (unsigned i = 0; i < GUEST_TLB_DATA_WAYS; ++i)
		CHECK(hit(GUEST_TLB_READ, eas[i], false, &pa) && pa == (rpns[i] << 12));

	/* 5th page in same set evicts way 0 (eas[0]) round-robin with no false hit; ways 1..3 survive. */
	CHECK(fill(GUEST_TLB_READ, &st, eas[4], &c).status == GUEST_TLB_FILL_OK);
	CHECK(tlb.stats.data_evicts[GUEST_TLB_READ] == 1u);
	CHECK(!hit(GUEST_TLB_READ, eas[0], false, &pa));
	for (unsigned i = 1u; i < 5u; ++i)
		CHECK(hit(GUEST_TLB_READ, eas[i], false, &pa) && pa == (rpns[i] << 12));

	/* Selective tlbie on eas[2]: clears ONLY matching EA[4:19] way, preserves ways with different bits 16..19. */
	guest_tlb_invalidate_page(&tlb, eas[2]);
	CHECK(!hit(GUEST_TLB_READ, eas[2], false, &pa));
	CHECK(hit(GUEST_TLB_READ, eas[1], false, &pa) && pa == (rpns[1] << 12));
	CHECK(hit(GUEST_TLB_READ, eas[3], false, &pa) && pa == (rpns[3] << 12));
	CHECK(hit(GUEST_TLB_READ, eas[4], false, &pa) && pa == (rpns[4] << 12));

	/* Selective guest_tlb_forget on eas[3]: clears ONLY eas[3], preserves eas[1] and eas[4]. */
	guest_tlb_forget(&tlb, GUEST_TLB_READ, eas[3]);
	CHECK(!hit(GUEST_TLB_READ, eas[3], false, &pa));
	CHECK(hit(GUEST_TLB_READ, eas[1], false, &pa) && pa == (rpns[1] << 12));
	CHECK(hit(GUEST_TLB_READ, eas[4], false, &pa) && pa == (rpns[4] << 12));

	/* 2) Rollback mode (NS_XLATE_CTLB_4WAY=0 -> guest_tlb_set_data_1way(true)): direct-mapped 1-way eviction. */
	guest_tlb_init(&tlb);
	guest_tlb_set_data_1way(&tlb, true);
	CHECK(fill(GUEST_TLB_READ, &st, eas[0], &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_READ, &st, eas[1], &c).status == GUEST_TLB_FILL_OK);
	CHECK(tlb.stats.data_evicts[GUEST_TLB_READ] == 1u);
	CHECK(!hit(GUEST_TLB_READ, eas[0], false, &pa));
	CHECK(hit(GUEST_TLB_READ, eas[1], false, &pa) && pa == (rpns[1] << 12));
}

static void test_apertures(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	install_pte(0x106u, 0x68ff5000u, 0x00999u, 0x182u);
	guest_tlb_init(&tlb);
	/* Without the aperture the EA translates through its PTE and is cached... */
	CHECK(fill(GUEST_TLB_READ, &st, 0x68ff5000u, &c).status == GUEST_TLB_FILL_OK);
	/* ...adding the forge KDP/EDP/IRP aperture flushes that entry. */
	CHECK(guest_tlb_add_aperture(&tlb, "forge-kdp-edp-irp", 0x68ff4000u, 0xc000u) == 0);
	uint32_t pa;
	CHECK(!hit(GUEST_TLB_READ, 0x68ff5000u, false, &pa));
	guest_tlb_fill_result_t r = fill(GUEST_TLB_WRITE, &st, 0x68ff5000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_APERTURE && r.aperture == 0);
	CHECK(!hit(GUEST_TLB_WRITE, 0x68ff5000u, false, &pa));
	CHECK(tlb.apertures[0].hits == 1 && tlb.stats.aperture_refusals == 1);
	CHECK(guest_tlb_find_aperture(&tlb, 0x68ffffffu) == 0);
	CHECK(guest_tlb_find_aperture(&tlb, 0x69000000u) == -1);
	/* Refusals: overlap, empty, wrap. */
	CHECK(guest_tlb_add_aperture(&tlb, "overlap", 0x68ffb000u, 0x2000u) == -1);
	CHECK(guest_tlb_add_aperture(&tlb, "empty", 0x10000000u, 0) == -1);
	CHECK(guest_tlb_add_aperture(&tlb, "wrap", 0xfffff000u, 0x2000u) == -1);
	CHECK(guest_tlb_add_aperture(&tlb, "rom-shadow", 0xffc00000u, 0x400000u) == 1);
	/* Sub-page apertures are refused: a page fill next to one would cache its bytes. */
	CHECK(guest_tlb_add_aperture(&tlb, "xlm-unaligned", 0x5fff0800u, 0x100u) == -1);
	CHECK(guest_tlb_add_aperture(&tlb, "size-unaligned", 0x50000000u, 0x1800u) == -1);
	for (uint32_t i = 2; i < GUEST_TLB_MAX_APERTURES; ++i)
		CHECK(guest_tlb_add_aperture(&tlb, "filler", 0x40000000u + i * 0x1000u, 0x1000u) ==
		      (int)i);
	CHECK(guest_tlb_add_aperture(&tlb, "one-too-many", 0x48000000u, 0x1000u) == -1);
	/* Real mode ignores apertures: DR=0 never translates. */
	st.msr = 0;
	CHECK(fill(GUEST_TLB_READ, &st, 0x68ff5000u, &c).status == GUEST_TLB_FILL_REAL);
}

/* #2871 perf2: g_guest_tlb_fetch_epoch must move on every change that can alter a FETCH
 * lookup's answer (a memo keyed on it, ppc-execute.cpp ns_xlate_jit_fetch_class, is exact only
 * then), and must NOT move on a hit or a data-only install (or the memo would never hit). */
static void test_fetch_epoch(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x20u);
	set_ibat(&st, 0, 0xfff00000u, 0x00f00000u, 0x7u, 0x2u, 0x1u);
	set_dbat(&st, 1, 0x68000000u, 0x00f00000u, 0x7u, 0x2u, 0x2u);
	set_ibat(&st, 1, 0x0ff00000u, 0x00e00000u, 0x7u, 0x2u, 0x1u);   /* shares slot 0xf13 with fff13000 */
	set_ibat(&st, 2, 0x1ff00000u, 0x00d00000u, 0x7u, 0x2u, 0x1u);   /* shares slot 0xf13 */
	set_ibat(&st, 3, 0x2ff00000u, 0x00c00000u, 0x7u, 0x2u, 0x1u);   /* shares slot 0xf13 */
	st.sr[3] = 0x333u;
	install_pte(0x333u, 0x3ff13000u, 0x00b13u, 0x2u);               /* 5th entry in slot 0xf13 -> evicts */
	uint64_t e = g_guest_tlb_fetch_epoch;
	guest_tlb_init(&tlb);
	CHECK(g_guest_tlb_fetch_epoch != e);                         /* init resets apertures */
	e = g_guest_tlb_fetch_epoch;
	/* Up to GUEST_TLB_FETCH_WAYS (4) colliding pages in the same set coexist with no eviction
	 * and no fetch-epoch bump. */
	guest_tlb_fill_result_t r = fill(GUEST_TLB_FETCH, &st, 0xfff13200u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch == e);   /* way 0 */
	r = fill(GUEST_TLB_FETCH, &st, 0x0ff13200u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch == e);   /* way 1 */
	r = fill(GUEST_TLB_FETCH, &st, 0x1ff13200u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch == e);   /* way 2 */
	r = fill(GUEST_TLB_FETCH, &st, 0x2ff13200u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch == e);   /* way 3 */
	uint32_t pa = 0;
	CHECK(hit(GUEST_TLB_FETCH, 0xfff13204u, false, &pa) && pa == 0x00f13204u);
	CHECK(hit(GUEST_TLB_FETCH, 0x0ff13204u, false, &pa) && pa == 0x00e13204u);
	CHECK(hit(GUEST_TLB_FETCH, 0x1ff13204u, false, &pa) && pa == 0x00d13204u);
	CHECK(hit(GUEST_TLB_FETCH, 0x2ff13204u, false, &pa) && pa == 0x00c13204u);
	CHECK(g_guest_tlb_fetch_epoch == e && tlb.stats.fetch_evicts == 0);
	/* 5th distinct page in slot 0xf13 evicts way 0 (0xfff13000) and MUST bump the epoch. */
	r = fill(GUEST_TLB_FETCH, &st, 0x3ff13200u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch != e && tlb.stats.fetch_evicts == 1);
	e = g_guest_tlb_fetch_epoch;
	r = fill(GUEST_TLB_FETCH, &st, 0xfff13200u, &c);                       /* evicts way 1 */
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch != e && tlb.stats.fetch_evicts == 2);
	e = g_guest_tlb_fetch_epoch;
	CHECK(hit(GUEST_TLB_FETCH, 0xfff13204u, false, &pa) && g_guest_tlb_fetch_epoch == e);
	/* tlbie with the same 12-bit slot (0xf13) but a DIFFERENT EA[4:19] (0xef13 vs 0xff13)
	 * must preserve 0xfff13000 and must NOT bump the fetch epoch. */
	guest_tlb_invalidate_page(&tlb, 0x0ef13000u);
	CHECK(g_guest_tlb_fetch_epoch == e);
	CHECK(hit(GUEST_TLB_FETCH, 0xfff13204u, false, &pa) && pa == 0x00f13204u);
	st.msr |= 0x10u;                                             /* DR=1 for the data fill */
	r = fill(GUEST_TLB_WRITE, &st, 0x6806d444u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch == e);   /* data install */
	/* #3493: data-only page invalidation clears READ/WRITE slots and counts page_invalidations
	 * without bumping g_guest_tlb_fetch_epoch when the FETCH slot is empty. */
	const uint64_t inv0 = tlb.stats.page_invalidations;
	guest_tlb_invalidate_page(&tlb, 0x6806d000u);
	CHECK(g_guest_tlb_fetch_epoch == e);
	CHECK(tlb.stats.page_invalidations == inv0 + 1u);
	CHECK(!hit(GUEST_TLB_WRITE, 0x6806d444u, false, &pa));
	CHECK(!hit(GUEST_TLB_READ, 0x6806d444u, false, &pa));
	/* Completely empty slot invalidation also leaves fetch epoch unchanged. */
	guest_tlb_invalidate_page(&tlb, 0x00001000u);
	CHECK(g_guest_tlb_fetch_epoch == e);
	CHECK(tlb.stats.page_invalidations == inv0 + 2u);
	/* Invalidating an occupied FETCH slot (same EA[4:19]) MUST clear ALL matching ways
	 * across segments and bump the fetch epoch. */
	guest_tlb_invalidate_page(&tlb, 0xfff13000u);
	CHECK(g_guest_tlb_fetch_epoch != e);
	CHECK(!hit(GUEST_TLB_FETCH, 0xfff13204u, false, &pa));
	CHECK(!hit(GUEST_TLB_FETCH, 0x1ff13204u, false, &pa));
	CHECK(!hit(GUEST_TLB_FETCH, 0x2ff13204u, false, &pa));
	CHECK(!hit(GUEST_TLB_FETCH, 0x3ff13204u, false, &pa));
	e = g_guest_tlb_fetch_epoch;
	/* Second invalidation on the now-empty FETCH slot must NOT bump again. */
	guest_tlb_invalidate_page(&tlb, 0xfff13000u);
	CHECK(g_guest_tlb_fetch_epoch == e);
	CHECK(tlb.stats.page_invalidations == inv0 + 4u);
	/* Invalidating an occupied FETCH slot via a different EA[0:3] with the same EA[4:19]
	 * (tlbie cross-segment semantics) MUST bump the fetch epoch. */
	r = fill(GUEST_TLB_FETCH, &st, 0xfff13200u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && g_guest_tlb_fetch_epoch == e);
	guest_tlb_invalidate_page(&tlb, 0x0ff13000u);
	CHECK(g_guest_tlb_fetch_epoch != e);
	CHECK(!hit(GUEST_TLB_FETCH, 0xfff13204u, false, &pa));
	e = g_guest_tlb_fetch_epoch;
	guest_tlb_flush_all(&tlb);
	CHECK(g_guest_tlb_fetch_epoch != e);                         /* flush (SDR1, tlbia) */
	e = g_guest_tlb_fetch_epoch;
	CHECK(guest_tlb_add_aperture(&tlb, "epoch-test", 0x50000000u, 0x1000u) >= 0);
	CHECK(g_guest_tlb_fetch_epoch != e);                         /* aperture registration */
}

static void test_fetch(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x20u);
	set_ibat(&st, 0, 0xfff00000u, 0x00f00000u, 0x7u, 0x2u, 0x1u);
	set_dbat(&st, 1, 0x68000000u, 0x00f00000u, 0x7u, 0x2u, 0x2u);
	const uint32_t pte1_pa = install_pte(0x100u, 0x00310000u, 0x00314u, 0x2u);
	install_pte(0x100u, 0x00320000u, 0x00320u, 0x08u | 0x2u);   /* G=1 */
	guest_tlb_init(&tlb);
	guest_tlb_fill_result_t r = fill(GUEST_TLB_FETCH, &st, 0xfff13200u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00f13200u);
	/* A DBAT does not satisfy a fetch. */
	r = fill(GUEST_TLB_FETCH, &st, 0x6806d444u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x40000000u);
	/* PTE fetch sets R. */
	r = fill(GUEST_TLB_FETCH, &st, 0x00310008u, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00314008u && r.rc_written);
	CHECK((pmem[pte1_pa / 4] & 0x180u) == 0x100u);
	uint32_t pa;
	CHECK(hit(GUEST_TLB_FETCH, 0x00310ffcu, false, &pa) && pa == 0x00314ffcu);
	CHECK(!hit(GUEST_TLB_READ, 0x00310ffcu, false, &pa));   /* fetch never seeds data */
	/* Guarded page and no-execute segment. */
	r = fill(GUEST_TLB_FETCH, &st, 0x00320000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x10000000u && r.rc_written);
	/* Fetch protection: key 1 with PP=00 denies; R is set, C is not. */
	install_pte(0x100u, 0x00340000u, 0x00340u, 0x0u);
	st.sr[0] |= 0x40000000u;
	r = fill(GUEST_TLB_FETCH, &st, 0x00340000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x08000000u && r.rc_written);
	/* Denied and Guarded: both SRR1 reasons. */
	install_pte(0x100u, 0x00350000u, 0x00350u, 0x08u);
	r = fill(GUEST_TLB_FETCH, &st, 0x00350000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x18000000u);
	st.sr[0] &= ~0x40000000u;
	/* PR keys fetch entries too. */
	CHECK(!hit(GUEST_TLB_FETCH, 0x00310000u, true, &pa));
	/* A fetch from a direct-store segment is an ISI with SRR1[3]. */
	st.sr[0xe] = 0x80000000u;
	r = fill(GUEST_TLB_FETCH, &st, 0xe0000000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x10000000u);
	st.sr[0] |= 0x10000000u;
	r = fill(GUEST_TLB_FETCH, &st, 0x00330000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && r.fault_bits == 0x10000000u);
}

static void test_direct_store_segment(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	st.sr[0xf] = 0x80000000u;
	guest_tlb_init(&tlb);
	CHECK(fill(GUEST_TLB_READ, &st, 0xf3000000u, &c).status == GUEST_TLB_FILL_DIRECT_STORE);
}

static void test_hle_resolver(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	install_pte(0x100u, 0x00700000u, 0x00704u, 0x2u);
	install_pte(0x100u, 0x00710000u, 0x00710u, 0x183u);   /* PP=11: read-only, key 0 */
	guest_tlb_init(&tlb);
	uint32_t pa = 0;
	guest_tlb_resolve_status_t s;
	s = guest_tlb_resolve_effective(&tlb, &st, 0x00700010u, false, read_be32, cas_be32,
	                                page_list, &c, &pa);
	CHECK(s == GUEST_TLB_RESOLVE_MAP && pa == 0x00704010u);
	s = guest_tlb_resolve_effective(&tlb, &st, 0x00700020u, false, read_be32, cas_be32,
	                                page_list, &c, &pa);
	CHECK(s == GUEST_TLB_RESOLVE_TLB && pa == 0x00704020u);

	/* Miss -> resident page-list frame, served but NOT cached (the CPU must still DSI). */
	c.page_list_ea_page = 0x00800000u;
	c.page_list_frame = 0x00804000u;
	s = guest_tlb_resolve_effective(&tlb, &st, 0x00800abcu, true, read_be32, cas_be32,
	                                page_list, &c, &pa);
	CHECK(s == GUEST_TLB_RESOLVE_PAGE_LIST && pa == 0x00804abcu);
	CHECK(!hit(GUEST_TLB_WRITE, 0x00800abcu, false, &pa));
	CHECK(!hit(GUEST_TLB_READ, 0x00800abcu, false, &pa));
	CHECK(tlb.stats.hle_page_list == 1);

	/* A write to a write-protected page-list page is the CPU's protection DSI. */
	c.page_list_wp = true;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x00800abcu, true, read_be32, cas_be32,
	                                  page_list, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_PROTECTION);
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x00800abcu, false, read_be32, cas_be32,
	                                  page_list, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST);
	c.page_list_wp = false;

	/* Nonresident and failing page lists are refused. */
	c.page_list_frame = 0xffffffffu;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x00800000u, false, read_be32, cas_be32,
	                                  page_list, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT);
	c.page_list_fail = true;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x00800000u, false, read_be32, cas_be32,
	                                  page_list, &c, &pa) == GUEST_TLB_RESOLVE_REFUSED_OTHER);
	c.page_list_fail = false;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x00800000u, false, read_be32, cas_be32,
	                                  0, &c, &pa) == GUEST_TLB_RESOLVE_REFUSED_OTHER);

	/* A protection fault is refused WITHOUT consulting the page list. */
	const unsigned calls = c.page_list_calls;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x00710000u, true, read_be32, cas_be32,
	                                  page_list, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_PROTECTION);
	CHECK(c.page_list_calls == calls);

	/* Aperture and real mode. */
	CHECK(guest_tlb_add_aperture(&tlb, "sheepmem", 0x5fff0000u, 0x10000u) == 0);
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x5fff0010u, false, read_be32, cas_be32,
	                                  page_list, &c, &pa) == GUEST_TLB_RESOLVE_APERTURE &&
	      pa == 0x5fff0010u);
	st.msr = 0;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x00800000u, true, read_be32, cas_be32,
	                                  page_list, &c, &pa) == GUEST_TLB_RESOLVE_REAL &&
	      pa == 0x00800000u);
}

static void test_bad_arguments(void)
{
	paged_mmu_arch_state_t st;
	reset(&st, 0x10u);
	guest_tlb_init(&tlb);
	guest_tlb_fill_result_t r;
	CHECK(guest_tlb_fill(0, GUEST_TLB_READ, &st, 0, read_be32, cas_be32, 0, &r) ==
	      GUEST_TLB_FILL_INVALID_ARGUMENT);
	CHECK(guest_tlb_fill(&tlb, GUEST_TLB_KIND_COUNT, &st, 0, read_be32, cas_be32, 0, &r) ==
	      GUEST_TLB_FILL_INVALID_ARGUMENT);
	CHECK(guest_tlb_fill(&tlb, GUEST_TLB_READ, 0, 0, read_be32, cas_be32, 0, &r) ==
	      GUEST_TLB_FILL_INVALID_ARGUMENT);
	uint32_t pa;
	CHECK(!guest_tlb_lookup(&tlb, GUEST_TLB_KIND_COUNT, 0, false, &pa));
	CHECK(guest_tlb_resolve_effective(0, &st, 0, false, read_be32, cas_be32, page_list, 0,
	                                  &pa) == GUEST_TLB_RESOLVE_INVALID_ARGUMENT);
}

static bool fallback_toggle(void *opaque, uint32_t)
{
	return *static_cast<const bool *>(opaque);
}

static void test_fallback_apertures(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	bool admit = true;
	guest_tlb_init(&tlb);
	CHECK(guest_tlb_add_aperture(&tlb, "eager", 0x68ff0000u, 0x10000u) == 0);
	CHECK(guest_tlb_add_fallback_aperture(&tlb, "fb-overlap", 0x68ff1000u, 0x1000u,
	                                      fallback_toggle, &admit) == -1);
	const uint64_t epoch_before = g_guest_tlb_fetch_epoch;
	const int fb = guest_tlb_add_fallback_aperture(&tlb, "upper-ram", 0x0fa22000u, 0x10000u,
	                                               fallback_toggle, &admit);
	CHECK(fb == 1);
	CHECK(g_guest_tlb_fetch_epoch != epoch_before);
	/* Eager lookup ignores fallback apertures. */
	CHECK(guest_tlb_find_aperture(&tlb, 0x0fa22f8au) == -1);
	CHECK(guest_tlb_find_aperture(&tlb, 0x68ff0000u) == 0);
	CHECK(guest_tlb_fallback_admitted(&tlb, 0x0fa22f8au));

	/* Unmapped miss + admit=true -> GUEST_TLB_FILL_APERTURE, faults count stays 0. */
	guest_tlb_fill_result_t r = fill(GUEST_TLB_READ, &st, 0x0fa22f8au, &c);
	CHECK(r.status == GUEST_TLB_FILL_APERTURE && r.aperture == fb && r.fault_bits == 0);
	CHECK(tlb.stats.faults[GUEST_TLB_READ] == 0);
	CHECK(tlb.apertures[fb].hits == 1 && tlb.stats.aperture_refusals == 1);
	uint32_t pa = 0;
	CHECK(!hit(GUEST_TLB_READ, 0x0fa22f8au, false, &pa));

	/* PTE mapping in the fallback range takes precedence over fallback! */
	install_pte(0x100u, 0x0fa22000u, 0x00123u, 0x3u);   /* PP=11: read-only */
	r = fill(GUEST_TLB_READ, &st, 0x0fa22f8au, &c);
	CHECK(r.status == GUEST_TLB_FILL_OK && r.pa == 0x00123f8au);
	CHECK(hit(GUEST_TLB_READ, 0x0fa22f8au, false, &pa) && pa == 0x00123f8au);

	/* Protection fault (write to RO page) is never turned into a fallback aperture. */
	r = fill(GUEST_TLB_WRITE, &st, 0x0fa22f8au, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && (r.fault_bits & 0x08000000u) != 0);
	CHECK(tlb.stats.faults[GUEST_TLB_WRITE] == 1 && tlb.apertures[fb].hits == 1);

	/* Unmapped miss with admit=false (VM demand paging) preserves kDsiNoTranslation. */
	admit = false;
	CHECK(!guest_tlb_fallback_admitted(&tlb, 0x0fa25000u));
	r = fill(GUEST_TLB_READ, &st, 0x0fa25000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && (r.fault_bits & 0x40000000u) != 0);
	CHECK(tlb.stats.faults[GUEST_TLB_READ] == 1 && tlb.apertures[fb].hits == 1);

	/* HLE resolver sees mapped / aperture / fault cleanly. */
	admit = true;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x0fa26010u, false, read_be32, cas_be32,
	                                  page_list, &c, &pa) == GUEST_TLB_RESOLVE_APERTURE &&
	      pa == 0x0fa26010u);
	admit = false;
	CHECK(guest_tlb_resolve_effective(&tlb, &st, 0x0fa26010u, false, read_be32, cas_be32,
	                                  page_list, &c, &pa) == GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT);

	/* Fetch behaves identically for fallback admit vs refuse. */
	st.msr = 0x20u;
	admit = true;
	r = fill(GUEST_TLB_FETCH, &st, 0x0fa27000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_APERTURE && r.aperture == fb);
	admit = false;
	r = fill(GUEST_TLB_FETCH, &st, 0x0fa27000u, &c);
	CHECK(r.status == GUEST_TLB_FILL_FAULT && (r.fault_bits & 0x40000000u) != 0);
}

static bool flat_info_cb(void *opaque, guest_tlb_flat_page_list_t *out)
{
	const ctx *c = (const ctx *)opaque;
	if (!c || c->flat_info_fail)
		return false;
	*out = c->flat_list;
	return true;
}

/* #2871 Stage 4 (S5 closure): HLE PAGE_LIST writes must atomically dirty the NanoKernel's
 * 68040 FlatPageList descriptor (and linked HTAB PTE when M68pdInHTAB is set), never dirty
 * on reads or write-protected pages, retry safely on concurrent mutation, and fail closed
 * if the dirty CAS cannot commit. */
static void test_flat_page_list_dirtying(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x10u);
	guest_tlb_init(&tlb);

	const uint32_t flat_pa = 0x00040000u;
	c.flat_list.flat_pa = flat_pa;
	c.flat_list.entries = 0x200u;
	c.flat_list.htaborg = kSdr1 & 0xffff0000u;
	c.flat_list.htab_bytes = 0x10000u;

	/* 1. Direct resident descriptor (M68pdInHTAB clear): clean frame 0x00081000 at EA page 0x10. */
	const uint32_t ea1 = 0x00010abcu;
	const uint32_t d1_idx = (flat_pa + (ea1 >> 12) * 4u) / 4u;
	pmem[d1_idx] = 0x00081000u | GUEST_TLB_M68PD_RESIDENT | 0x420u /* Global|CacheNotIO */;

	uint32_t pa = 0;
	/* Read resolves via PAGE_LIST with 0 CAS calls and leaves U/M clear. */
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea1, false, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST);
	CHECK(pa == 0x00081abcu);
	CHECK(c.cas_calls == 0);
	CHECK((pmem[d1_idx] & (GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED)) == 0);
	CHECK(tlb.stats.hle_page_list == 1 && tlb.stats.hle_page_list_reads == 1 &&
	      tlb.stats.hle_page_list_writes == 0);
	CHECK(!hit(GUEST_TLB_READ, ea1, false, &pa));   /* never cached for CPU */

	/* Write resolves via PAGE_LIST, atomically sets M68pdUsed|M68pdModified, preserves flags. */
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea1, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST);
	CHECK(pa == 0x00081abcu);
	CHECK(c.cas_calls == 1);
	CHECK(pmem[d1_idx] == (0x00081000u | GUEST_TLB_M68PD_RESIDENT | 0x420u |
	                       GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED));
	CHECK(tlb.stats.hle_page_list_writes == 1 && tlb.stats.hle_page_list_dirty_updates == 1);
	CHECK(!hit(GUEST_TLB_WRITE, ea1, false, &pa));  /* still uncached: CPU must take DSI */

	/* Already dirty: second write needs 0 CAS calls. */
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea1, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST);
	CHECK(c.cas_calls == 1 && tlb.stats.hle_page_list_writes == 2);

	/* 2. Negative: write-protected direct descriptor must refuse without dirtying. */
	const uint32_t ea_wp = 0x00011004u;
	const uint32_t d_wp_idx = (flat_pa + (ea_wp >> 12) * 4u) / 4u;
	pmem[d_wp_idx] = 0x00082000u | GUEST_TLB_M68PD_RESIDENT | GUEST_TLB_M68PD_WRITE_PROTECT;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_wp, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_PROTECTION);
	CHECK(c.cas_calls == 1);
	CHECK((pmem[d_wp_idx] & (GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED)) == 0);
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_wp, false, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST &&
	      pa == 0x00082004u);

	/* 3. Negative: non-resident descriptor refuses with NONRESIDENT and zero CAS. */
	const uint32_t ea_nr = 0x00012000u;
	const uint32_t d_nr_idx = (flat_pa + (ea_nr >> 12) * 4u) / 4u;
	pmem[d_nr_idx] = 0x00010000u;   /* M68pdInited, M68pdResident clear */
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_nr, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT);
	CHECK(c.cas_calls == 1 && pmem[d_nr_idx] == 0x00010000u);

	/* 4. M68pdInHTAB set (linked PTE under a non-matching VSID so HTAB walk misses):
	 *    write must mark BOTH pte1 (R|C) and FlatPageList descriptor (U|M). */
	const uint32_t ea_htab = 0x00013020u;
	const uint32_t pte1_pa = install_pte(0x777u /* alien VSID */, ea_htab, 0x00083u, 0x2u);
	const uint32_t pte_index = (pte1_pa - 4u - c.flat_list.htaborg) >> 3;
	const uint32_t d_htab_idx = (flat_pa + (ea_htab >> 12) * 4u) / 4u;
	pmem[d_htab_idx] = (pte_index << 12) | GUEST_TLB_M68PD_IN_HTAB | GUEST_TLB_M68PD_RESIDENT;
	/* Read leaves both PTE and descriptor clean. */
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_htab, false, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST &&
	      pa == 0x00083020u);
	CHECK((pmem[pte1_pa / 4] & 0x180u) == 0 && (pmem[d_htab_idx] & 0x18u) == 0);
	/* Write marks both pte1 (R|C = 0x180) and desc (U|M = 0x18). */
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_htab, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST &&
	      pa == 0x00083020u);
	CHECK((pmem[pte1_pa / 4] & 0x180u) == 0x180u);
	CHECK((pmem[d_htab_idx] & 0x18u) == 0x18u);
	CHECK(tlb.stats.hle_page_list_dirty_inhtab == 1);

	/* 5. Negative: M68pdInHTAB pointing to PP=11 read-only PTE refuses without dirtying. */
	const uint32_t ea_ro_htab = 0x00014000u;
	const uint32_t ro_pte1_pa = install_pte(0x778u, ea_ro_htab, 0x00084u, 0x3u /* PP=11 */);
	const uint32_t ro_idx = (ro_pte1_pa - 4u - c.flat_list.htaborg) >> 3;
	const uint32_t d_ro_idx = (flat_pa + (ea_ro_htab >> 12) * 4u) / 4u;
	pmem[d_ro_idx] = (ro_idx << 12) | GUEST_TLB_M68PD_IN_HTAB | GUEST_TLB_M68PD_RESIDENT;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_ro_htab, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_PROTECTION);
	CHECK((pmem[ro_pte1_pa / 4] & 0x180u) == 0 && (pmem[d_ro_idx] & 0x18u) == 0);

	/* 6. Negative: M68pdInHTAB pointing to invalid PTE (V=0) or out-of-range index fails closed. */
	pmem[(ro_pte1_pa - 4u) / 4] &= ~0x80000000u;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_ro_htab, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_OTHER);
	pmem[d_ro_idx] = (0xfffffu << 12) | GUEST_TLB_M68PD_IN_HTAB | GUEST_TLB_M68PD_RESIDENT;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_ro_htab, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_OTHER);

	/* 7. CAS race retry & fail-closed mutation tests. */
	const uint32_t ea_race = 0x00015008u;
	const uint32_t d_race_idx = (flat_pa + (ea_race >> 12) * 4u) / 4u;
	/* 7a. Concurrent remap during CAS: retry resolves & dirties the NEW frame. */
	pmem[d_race_idx] = 0x00085000u | GUEST_TLB_M68PD_RESIDENT;
	c.lose = 1;
	c.lose_replace_active = true;
	c.lose_replace_word = 0x00099000u | GUEST_TLB_M68PD_RESIDENT;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_race, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_PAGE_LIST);
	CHECK(pa == 0x00099008u);
	CHECK(pmem[d_race_idx] == (0x00099000u | GUEST_TLB_M68PD_RESIDENT |
	                           GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED));
	CHECK(tlb.stats.hle_page_list_dirty_retries == 1);

	/* 7b. Concurrent eviction to non-resident during CAS: retry refuses NONRESIDENT. */
	pmem[d_race_idx] = 0x00085000u | GUEST_TLB_M68PD_RESIDENT;
	c.lose = 1;
	c.lose_replace_active = true;
	c.lose_replace_word = 0x00010000u;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_race, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT);
	CHECK(pmem[d_race_idx] == 0x00010000u);

	/* 7c. Concurrent write-protect during CAS: retry refuses PROTECTION without dirtying. */
	pmem[d_race_idx] = 0x00085000u | GUEST_TLB_M68PD_RESIDENT;
	c.lose = 1;
	c.lose_replace_active = true;
	c.lose_replace_word = 0x00085000u | GUEST_TLB_M68PD_RESIDENT | GUEST_TLB_M68PD_WRITE_PROTECT;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_race, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_PROTECTION);
	CHECK((pmem[d_race_idx] & 0x18u) == 0);

	/* 7d. Backend failure / NULL cas / retry exhaustion: fail closed, NEVER serve undirtied write. */
	pmem[d_race_idx] = 0x00085000u | GUEST_TLB_M68PD_RESIDENT;
	c.cas_backend_fail = true;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_race, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_OTHER);
	c.cas_backend_fail = false;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_race, true, read_be32, NULL,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_OTHER);
	c.lose_forever = true;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_race, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) ==
	      GUEST_TLB_RESOLVE_REFUSED_OTHER);
	c.lose_forever = false;

	/* 8. HLE write source split counters: MAP (fill) vs TLB (hit) vs PAGE_LIST. */
	const uint32_t ea_mapped = 0x00016000u;
	install_pte(0x100u, ea_mapped, 0x00086u, 0x2u);
	const uint64_t map_w0 = tlb.stats.hle_map_writes;
	const uint64_t tlb_w0 = tlb.stats.hle_tlb_writes;
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_mapped, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_MAP);
	CHECK(tlb.stats.hle_map_writes == map_w0 + 1 && tlb.stats.hle_tlb_writes == tlb_w0);
	CHECK(guest_tlb_resolve_effective_flat(&tlb, &st, ea_mapped + 4u, true, read_be32, cas_be32,
	                                       flat_info_cb, &c, &pa) == GUEST_TLB_RESOLVE_TLB);
	CHECK(tlb.stats.hle_map_writes == map_w0 + 1 && tlb.stats.hle_tlb_writes == tlb_w0 + 1);
}

static guest_tlb_pa_index_t pa_idx;

/* #2871 Stage 4: bounded PA->EA reverse index for icbi cross-alias & frame reuse. */
static void test_pa_reverse_index(void)
{
	guest_tlb_pa_index_init(&pa_idx);
	guest_tlb_init(&tlb);

	/* 1. Multi-EA alias: EA1 and EA2 map the same PA; EA3 maps an unrelated PA. */
	const uint32_t pa1 = 0x00123000u;
	const uint32_t pa_other = 0x00456000u;
	const uint32_t ea1 = 0x01000000u;
	const uint32_t ea2 = 0x02000000u;
	const uint32_t ea3 = 0x03000000u;
	guest_tlb_pa_index_record(&pa_idx, pa1 | 0x44u, ea1 | 0x10u);
	guest_tlb_pa_index_record(&pa_idx, pa1, ea2);
	guest_tlb_pa_index_record(&pa_idx, pa1, ea1);   /* dedup */
	guest_tlb_pa_index_record(&pa_idx, pa_other, ea3);
	CHECK(pa_idx.stats.inserts == 3 && pa_idx.stats.dedup_hits == 1);

	/* 2. Persistence across tlbie / flush_all (neither flushes the JIT cache). */
	guest_tlb_invalidate_page(&tlb, ea1);
	guest_tlb_flush_all(&tlb);

	/* 3. icbi on EA2 -> PA1 must return EA1 (not EA2, not EA3) and bump fetch epoch. */
	uint32_t out[4] = {};
	bool overflow = true;
	const uint64_t ep0 = g_guest_tlb_fetch_epoch;
	unsigned n = guest_tlb_pa_index_take_aliases(&pa_idx, pa1, ea2, out, 4, &overflow);
	CHECK(n == 1 && out[0] == ea1 && !overflow);
	CHECK(g_guest_tlb_fetch_epoch != ep0);
	CHECK(pa_idx.stats.alias_hits == 1);

	/* 4. EA2 was kept in the bucket (for interpreter sub-page icbi safety): a later icbi
	 *    on EA1 (or IR=0 PA1) must still find and evict EA2. */
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa1, pa1, out, 4, &overflow);
	CHECK(n == 1 && out[0] == ea2 && !overflow);

	/* 5. Second icbi after removal returns 0 until EA1 is re-recorded (forced by epoch bump). */
	const uint64_t ep1 = g_guest_tlb_fetch_epoch;
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa1, ea2, out, 4, &overflow);
	CHECK(n == 0 && !overflow && g_guest_tlb_fetch_epoch == ep1);
	guest_tlb_pa_index_record(&pa_idx, pa1, ea1);
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa1, ea2, out, 4, &overflow);
	CHECK(n == 1 && out[0] == ea1 && !overflow);

	/* 6. Negative: unrelated PA still intact and never touched by PA1 icbi. */
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa_other, 0x09000000u, out, 4, &overflow);
	CHECK(n == 1 && out[0] == ea3 && !overflow);

	/* 7. Bucket overflow fail-safe: >GUEST_TLB_PA_WAYS entries in one bucket latches overflow. */
	const uint32_t pa_ovf = 0x00200000u;
	const uint32_t pa_safe = 0x00201000u;   /* distinct bucket */
	guest_tlb_pa_index_record(&pa_idx, pa_safe, 0x05000000u);
	for (uint32_t i = 0; i < GUEST_TLB_PA_WAYS; ++i)
		guest_tlb_pa_index_record(&pa_idx, pa_ovf, 0x04000000u + i * 0x10000u);
	CHECK(pa_idx.stats.bucket_overflows == 0);
	guest_tlb_pa_index_record(&pa_idx, pa_ovf, 0x04ff0000u);   /* 5th entry overflows bucket */
	CHECK(pa_idx.stats.bucket_overflows == 1);

	/* Querying the overflowed bucket reports overflow=true; unrelated bucket stays exact. */
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa_ovf, 0x04000000u, out, 4, &overflow);
	CHECK(n == 0 && overflow && pa_idx.stats.overflow_flushes == 1);
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa_safe, 0x05ff0000u, out, 4, &overflow);
	CHECK(n == 1 && out[0] == 0x05000000u && !overflow);

	/* Reset clears overflow & entries, preserves cumulative stats, bumps fetch epoch. */
	const uint64_t ep2 = g_guest_tlb_fetch_epoch;
	guest_tlb_pa_index_reset(&pa_idx);
	CHECK(g_guest_tlb_fetch_epoch != ep2);
	CHECK(pa_idx.stats.overflow_flushes == 1 && pa_idx.stats.bucket_overflows == 1);
	guest_tlb_pa_index_record(&pa_idx, pa_ovf, 0x06000000u);
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa_ovf, 0x06100000u, out, 4, &overflow);
	CHECK(n == 1 && out[0] == 0x06000000u && !overflow);

	/* 8. Output capacity exhaustion also signals overflow=true (never drops aliases silently). */
	guest_tlb_pa_index_record(&pa_idx, pa_ovf, 0x07000000u);
	guest_tlb_pa_index_record(&pa_idx, pa_ovf, 0x07010000u);
	n = guest_tlb_pa_index_take_aliases(&pa_idx, pa_ovf, 0x07ff0000u, out, 1, &overflow);
	CHECK(n == 1 && overflow);
}

static void test_eager_aperture_bitmap(void)
{
	/* 1. Null pointer and zero-initialized guest_tlb_t (without guest_tlb_init) are safe. */
	CHECK(!guest_tlb_maybe_eager_aperture(0, 0x68ff0000u));
	CHECK(guest_tlb_find_aperture(0, 0x68ff0000u) == -1);
	guest_tlb_t zero_tlb = {};
	for (uint32_t c = 0; c < 256u; ++c) {
		const uint32_t ea = c << 24;
		CHECK(!guest_tlb_maybe_eager_aperture(&zero_tlb, ea));
		CHECK(guest_tlb_find_aperture(&zero_tlb, ea) == -1);
	}

	/* 2. Single-page eager aperture sets only its 16 MiB chunk bit; non-matching EA in same
	 *    chunk passes pre-filter but returns -1 from exact scan. */
	guest_tlb_init(&tlb);
	CHECK(guest_tlb_add_aperture(&tlb, "single-page", 0x68ff4000u, 0x1000u) == 0);
	CHECK(guest_tlb_maybe_eager_aperture(&tlb, 0x68ff4000u));
	CHECK(guest_tlb_find_aperture(&tlb, 0x68ff4000u) == 0);
	CHECK(guest_tlb_find_aperture(&tlb, 0x68ff4fffu) == 0);
	CHECK(guest_tlb_maybe_eager_aperture(&tlb, 0x68000000u));
	CHECK(guest_tlb_find_aperture(&tlb, 0x68000000u) == -1);
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x67fff000u));
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x69000000u));

	/* 3. Multi-chunk boundary-crossing aperture sets both chunks and no neighbors. */
	CHECK(guest_tlb_add_aperture(&tlb, "cross-chunk", 0x0fff0000u, 0x20000u) == 1);
	CHECK(guest_tlb_maybe_eager_aperture(&tlb, 0x0fff0000u));
	CHECK(guest_tlb_maybe_eager_aperture(&tlb, 0x1000f000u));
	CHECK(guest_tlb_find_aperture(&tlb, 0x0fff0000u) == 1);
	CHECK(guest_tlb_find_aperture(&tlb, 0x1000ffffu) == 1);
	CHECK(guest_tlb_find_aperture(&tlb, 0x10010000u) == -1);
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x0e000000u));
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x11000000u));

	/* 4. Top-of-32-bit-space aperture ending at 0x100000000 never wraps. */
	CHECK(guest_tlb_add_aperture(&tlb, "top-of-space", 0xffff0000u, 0x10000u) == 2);
	CHECK(guest_tlb_maybe_eager_aperture(&tlb, 0xffff0000u));
	CHECK(guest_tlb_find_aperture(&tlb, 0xffff0000u) == 2);
	CHECK(guest_tlb_find_aperture(&tlb, 0xffffffffu) == 2);
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x00000000u));
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0xfe000000u));

	/* 5. Fallback-only aperture must NOT set eager bitmap bits. */
	bool admit = true;
	CHECK(guest_tlb_add_fallback_aperture(&tlb, "fallback-only", 0x20000000u, 0x10000u,
	                                      fallback_toggle, &admit) == 3);
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x20000000u));
	CHECK(guest_tlb_find_aperture(&tlb, 0x20000000u) == -1);
	CHECK(guest_tlb_fallback_admitted(&tlb, 0x20000000u));

	/* 6. guest_tlb_init() resets the entire eager bitmap to zero. */
	guest_tlb_init(&tlb);
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x68ff4000u));
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x0fff0000u));
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0x1000f000u));
	CHECK(!guest_tlb_maybe_eager_aperture(&tlb, 0xffff0000u));
	CHECK(guest_tlb_find_aperture(&tlb, 0x68ff4000u) == -1);
}

/* #3493: mtsr/mtsrin segment-scoped flush clears only PTE-backed entries in sr_idx,
 * preserves BAT entries in sr_idx and PTE entries in other segments, and bumps
 * g_guest_tlb_fetch_epoch iff at least one FETCH PTE entry in sr_idx was cleared. */
static void test_flush_segment(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x30u);                                           /* DR=1, IR=1 */
	st.sr[2] = 0x200u;                                           /* VSID 0x200 for seg 2 */
	st.sr[3] = 0x300u;                                           /* VSID 0x300 for seg 3 */
	/* DBAT0 and IBAT0 cover [0x21000000, 0x21100000) inside segment 2. */
	set_dbat(&st, 0, 0x21000000u, 0x00400000u, 0x7u, 0x2u, 0x2u);
	set_ibat(&st, 0, 0x21000000u, 0x00400000u, 0x7u, 0x2u, 0x1u);
	install_pte(0x200u, 0x20010000u, 0x00510u, 0x2u);            /* seg 2 PTE */
	install_pte(0x300u, 0x30020000u, 0x00520u, 0x2u);            /* seg 3 PTE */

	guest_tlb_init(&tlb);
	uint32_t pa = 0;

	/* Seed seg 2 data-only PTE (READ+WRITE), seg 3 PTE (READ+WRITE+FETCH),
	 * and seg 2 BAT (READ+WRITE+FETCH). */
	CHECK(fill(GUEST_TLB_WRITE, &st, 0x20010004u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_WRITE, &st, 0x30020004u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_FETCH, &st, 0x30020004u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_WRITE, &st, 0x21001004u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_FETCH, &st, 0x21001004u, &c).status == GUEST_TLB_FILL_OK);

	/* Out-of-range sr_idx and NULL tlb are clean no-ops. */
	const uint64_t fl0 = tlb.stats.flushes;
	uint64_t ep = g_guest_tlb_fetch_epoch;
	guest_tlb_flush_segment(NULL, 2u);
	guest_tlb_flush_segment(&tlb, 16u);
	CHECK(tlb.stats.flushes == fl0 && g_guest_tlb_fetch_epoch == ep);

	/* Flush segment 2 with data-only PTE + BAT FETCH in segment 2:
	 * seg 2 data PTEs cleared; seg 2 BATs + seg 3 PTEs preserved; fetch epoch unchanged. */
	guest_tlb_flush_segment(&tlb, 2u);
	CHECK(tlb.stats.flushes == fl0 + 1u);
	CHECK(g_guest_tlb_fetch_epoch == ep);
	CHECK(!hit(GUEST_TLB_READ, 0x20010004u, false, &pa));
	CHECK(!hit(GUEST_TLB_WRITE, 0x20010004u, false, &pa));
	CHECK(hit(GUEST_TLB_READ, 0x30020004u, false, &pa) && pa == 0x00520004u);
	CHECK(hit(GUEST_TLB_WRITE, 0x30020004u, false, &pa) && pa == 0x00520004u);
	CHECK(hit(GUEST_TLB_FETCH, 0x30020004u, false, &pa) && pa == 0x00520004u);
	CHECK(hit(GUEST_TLB_READ, 0x21001004u, false, &pa) && pa == 0x00401004u);
	CHECK(hit(GUEST_TLB_WRITE, 0x21001004u, false, &pa) && pa == 0x00401004u);
	CHECK(hit(GUEST_TLB_FETCH, 0x21001004u, false, &pa) && pa == 0x00401004u);

	/* Now install a FETCH PTE in segment 2; flushing segment 2 MUST clear it and bump
	 * g_guest_tlb_fetch_epoch while still preserving seg 2 IBAT and seg 3 FETCH PTE. */
	CHECK(fill(GUEST_TLB_FETCH, &st, 0x20010004u, &c).status == GUEST_TLB_FILL_OK);
	ep = g_guest_tlb_fetch_epoch;
	guest_tlb_flush_segment(&tlb, 2u);
	CHECK(tlb.stats.flushes == fl0 + 2u);
	CHECK(g_guest_tlb_fetch_epoch != ep);
	CHECK(!hit(GUEST_TLB_FETCH, 0x20010004u, false, &pa));
	CHECK(hit(GUEST_TLB_FETCH, 0x21001004u, false, &pa) && pa == 0x00401004u);
	CHECK(hit(GUEST_TLB_FETCH, 0x30020004u, false, &pa) && pa == 0x00520004u);
}

/* Side- and range-scoped BAT flush:
 *  - invalid-to-invalid (Vs=Vp=0 on both old and new BATU) is a no-op
 *  - DBAT clears READ/WRITE (both BAT and PTE routes) matching old or new BATU only,
 *    preserving outside data entries and ALL FETCH entries (never bumps fetch epoch)
 *  - IBAT clears FETCH (both BAT and PTE routes) matching old or new BATU only,
 *    preserving ALL READ/WRITE entries and outside FETCH entries, bumping fetch epoch
 *    iff at least one FETCH entry was cleared. */
static void test_flush_bat(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x30u);                                           /* DR=1, IR=1 */
	st.sr[2] = 0x200u;
	st.sr[4] = 0x400u;
	/* Small 128 KiB DBAT0/IBAT0 at [0x21000000, 0x21020000) (bl=0, contiguous fast path). */
	set_dbat(&st, 0, 0x21000000u, 0x00400000u, 0x0u, 0x2u, 0x2u);
	set_ibat(&st, 0, 0x21000000u, 0x00400000u, 0x0u, 0x2u, 0x1u);
	/* PTEs: one inside [0x21040000, 0x21060000) (new BAT target), one outside in seg 2,
	 * two in seg 4 (large 32 MiB BAT test).  Distinct 12-bit TLB slots so direct-mapped
	 * READ/WRITE entries coexist cleanly. */
	install_pte(0x200u, 0x21042000u, 0x00542u, 0x2u);
	install_pte(0x200u, 0x22003000u, 0x00553u, 0x2u);
	install_pte(0x400u, 0x41004000u, 0x00614u, 0x2u);
	install_pte(0x400u, 0x44005000u, 0x00645u, 0x2u);

	guest_tlb_init(&tlb);
	uint32_t pa = 0;

	/* Seed READ+WRITE+FETCH across all 5 addresses. */
	const uint32_t eas[5] = { 0x21001004u, 0x21042004u, 0x22003004u, 0x41004004u, 0x44005004u };
	for (unsigned i = 0; i < 5u; ++i) {
		CHECK(fill(GUEST_TLB_WRITE, &st, eas[i], &c).status == GUEST_TLB_FILL_OK);
		CHECK(fill(GUEST_TLB_FETCH, &st, eas[i], &c).status == GUEST_TLB_FILL_OK);
	}

	/* Invalid-to-invalid BATU is a complete no-op. */
	const uint64_t fl0 = tlb.stats.flushes;
	uint64_t ep = g_guest_tlb_fetch_epoch;
	guest_tlb_flush_bat(&tlb, true, 0x21000000u, 0x21040000u);   /* both have Vs=Vp=0 */
	guest_tlb_flush_bat(&tlb, false, 0u, 0x21000000u);           /* both have Vs=Vp=0 */
	CHECK(tlb.stats.flushes == fl0 && g_guest_tlb_fetch_epoch == ep);
	for (unsigned i = 0; i < 5u; ++i) {
		CHECK(hit(GUEST_TLB_WRITE, eas[i], false, &pa));
		CHECK(hit(GUEST_TLB_FETCH, eas[i], false, &pa));
	}

	/* DBAT move: old [0x21000000, +128K) -> new [0x21040000, +128K) (shadows PTE at 0x21042000).
	 * Must clear READ+WRITE at 0x21001004 (old BAT) and 0x21042004 (new BAT shadowing PTE),
	 * preserve 0x22003004/0x41004004/0x44005004 data, preserve ALL FETCH, and NOT bump epoch. */
	const uint32_t old_u = 0x21000000u | (0x0u << 2) | 0x2u;
	const uint32_t new_u = 0x21040000u | (0x0u << 2) | 0x2u;
	guest_tlb_flush_bat(&tlb, true, old_u, new_u);
	CHECK(tlb.stats.flushes == fl0 + 1u && g_guest_tlb_fetch_epoch == ep);
	CHECK(!hit(GUEST_TLB_READ, 0x21001004u, false, &pa));
	CHECK(!hit(GUEST_TLB_WRITE, 0x21001004u, false, &pa));
	CHECK(!hit(GUEST_TLB_READ, 0x21042004u, false, &pa));
	CHECK(!hit(GUEST_TLB_WRITE, 0x21042004u, false, &pa));
	CHECK(hit(GUEST_TLB_WRITE, 0x22003004u, false, &pa) && pa == 0x00553004u);
	CHECK(hit(GUEST_TLB_WRITE, 0x41004004u, false, &pa) && pa == 0x00614004u);
	for (unsigned i = 0; i < 5u; ++i)
		CHECK(hit(GUEST_TLB_FETCH, eas[i], false, &pa));

	/* Re-seed 0x21001004 and 0x21042004 data so we can verify IBAT leaves data untouched. */
	CHECK(fill(GUEST_TLB_WRITE, &st, 0x21001004u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_WRITE, &st, 0x21042004u, &c).status == GUEST_TLB_FILL_OK);

	/* IBAT flush covering an empty segment (seg 7): must NOT bump fetch epoch. */
	guest_tlb_flush_bat(&tlb, false, 0x70000000u | 0x2u, 0u);
	CHECK(g_guest_tlb_fetch_epoch == ep);

	/* IBAT move: old [0x21000000, +128K) -> new [0x21040000, +128K).
	 * Must clear FETCH at both, preserve FETCH at 0x22003004/0x41004004/0x44005004,
	 * preserve ALL READ/WRITE entries, and bump fetch epoch. */
	guest_tlb_flush_bat(&tlb, false, old_u, new_u);
	CHECK(g_guest_tlb_fetch_epoch != ep);
	ep = g_guest_tlb_fetch_epoch;
	CHECK(!hit(GUEST_TLB_FETCH, 0x21001004u, false, &pa));
	CHECK(!hit(GUEST_TLB_FETCH, 0x21042004u, false, &pa));
	CHECK(hit(GUEST_TLB_FETCH, 0x22003004u, false, &pa) && pa == 0x00553004u);
	CHECK(hit(GUEST_TLB_FETCH, 0x41004004u, false, &pa) && pa == 0x00614004u);
	CHECK(hit(GUEST_TLB_WRITE, 0x21001004u, false, &pa) && pa == 0x00401004u);
	CHECK(hit(GUEST_TLB_WRITE, 0x21042004u, false, &pa) && pa == 0x00542004u);

	/* Large 32 MiB BAT (bl=0xff, >= 16 MiB full-scan path): [0x40000000, 0x42000000) covers
	 * 0x41004004 but NOT 0x44005004. */
	const uint32_t big_u = 0x40000000u | (0xffu << 2) | 0x3u;
	guest_tlb_flush_bat(&tlb, true, big_u, 0u);
	CHECK(g_guest_tlb_fetch_epoch == ep);
	CHECK(!hit(GUEST_TLB_WRITE, 0x41004004u, false, &pa));
	CHECK(hit(GUEST_TLB_WRITE, 0x44005004u, false, &pa) && pa == 0x00645004u);
	CHECK(hit(GUEST_TLB_FETCH, 0x41004004u, false, &pa) && pa == 0x00614004u);

	guest_tlb_flush_bat(&tlb, false, big_u, 0u);
	CHECK(g_guest_tlb_fetch_epoch != ep);
	CHECK(!hit(GUEST_TLB_FETCH, 0x41004004u, false, &pa));
	CHECK(hit(GUEST_TLB_FETCH, 0x44005004u, false, &pa) && pa == 0x00645004u);
}

/* #36 Item 10.2b: verify O(populated) PTE occupancy bitmap across segment overwrite + BAT coexistence. */
static void test_flush_segment_bitmap_overwrite(void)
{
	paged_mmu_arch_state_t st;
	ctx c = {};
	reset(&st, 0x30u);                                           /* DR=1, IR=1 */
	st.sr[2] = 0x200u;
	st.sr[3] = 0x300u;
	/* DBAT0 covers [0x20020000, 0x20040000) -> 0x00060000 (seg 2 BAT, 128 KiB aligned). */
	set_dbat(&st, 0, 0x20020000u, 0x00060000u, 0x0u, 0x2u, 0x2u);
	/* PTE in seg 2 at slot 5 (0x20005000), PTE in seg 3 at same slot 5 (0x30005000),
	 * plus distinct PTE in seg 2 at slot 9 (0x20009000). */
	install_pte(0x200u, 0x20005000u, 0x00040u, 0x2u);
	install_pte(0x300u, 0x30005000u, 0x00041u, 0x2u);
	install_pte(0x200u, 0x20009000u, 0x00042u, 0x2u);
	guest_tlb_init(&tlb);
	CHECK(fill(GUEST_TLB_READ, &st, 0x20021000u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_READ, &st, 0x20005000u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_READ, &st, 0x30005000u, &c).status == GUEST_TLB_FILL_OK);
	CHECK(fill(GUEST_TLB_READ, &st, 0x20009000u, &c).status == GUEST_TLB_FILL_OK);
	/* Flush seg 2: must clear 0x20009000, preserve seg 3's 0x30005000 (which overwrote slot 5),
	 * and preserve seg 2's DBAT entry 0x20021000 (with bat_seg_mask keeping any_seg_mask set). */
	guest_tlb_flush_segment(&tlb, 2u);
	uint32_t pa = 0;
	CHECK(!hit(GUEST_TLB_READ, 0x20009000u, false, &pa));
	CHECK(hit(GUEST_TLB_READ, 0x30005000u, false, &pa) && pa == 0x00041000u);
	CHECK(hit(GUEST_TLB_READ, 0x20021000u, false, &pa) && pa == 0x00061000u);
	CHECK((tlb.any_seg_mask[GUEST_TLB_READ] & (1u << 2)) != 0);
	CHECK(tlb.pte_word_mask[GUEST_TLB_READ][2] == 0);
	/* Subsequent DBAT flush of seg 2 must still clear the surviving BAT entry. */
	guest_tlb_flush_bat(&tlb, true, st.bat[8], 0u);
	CHECK(!hit(GUEST_TLB_READ, 0x20021000u, false, &pa));
}

int main()
{
	test_real_mode_is_not_cached();
	test_dbat_fill_and_hit();
	test_dbat_read_only();
	test_pte_rc_rules();
	test_pte_protection_and_keys();
	test_i2288_unmapped_store_is_a_dsi();
	test_problem_state_is_in_the_tag();
	test_cas_lost_rewalks();
	test_invalidation();
	test_direct_mapped_eviction_has_no_false_hit();
	test_apertures();
	test_fallback_apertures();
	test_eager_aperture_bitmap();
	test_fetch();
	test_fetch_epoch();
	test_flush_segment();
	test_flush_bat();
	test_flush_segment_bitmap_overwrite();
	test_direct_store_segment();
	test_hle_resolver();
	test_flat_page_list_dirtying();
	test_pa_reverse_index();
	test_bad_arguments();
	printf("test_guest_tlb: %d checks passed\n", n_pass);
	return 0;
}
