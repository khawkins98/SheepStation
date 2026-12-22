/*
 *  test_nk_window_guard.cpp - #1882 NanoKernel-window guard planning/classification.
 *
 *  The fixtures are the MEASURED live bank tables, not invented shapes:
 *   - every retained v02.27 256 MiB dump (IRP 0x0fdf4000 + 0xDF0), e.g.
 *     /Users/Shared/macemu/dumps/i1704-pair-20260920/C-ram-at-exit.bin.gz (gzipped 2026-09-23)
 *   - the QEMU mac99 oracle, 9.2.2 CD's own ROM, 512 MiB (IRP 0x1f7f4000 + 0xDF0)
 *  and the NK EXT vector each run published (KDP+0x374 = 0x00f14880).
 */
#include "nk_window_guard.h"

#include <stdio.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
	fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail = 1; } } while (0)

static const uint32_t kV0227Banks[] = {
	0x00004000u, 0x00bfc000u, 0x00e58000u, 0x000a7000u,
	0x01000000u, 0x00181000u, 0x01184000u, 0x0ee7c000u,
};
static const uint32_t kQemu922Banks[] = {
	0x00004000u, 0x00bfc000u, 0x00e58000u, 0x000a7000u,
	0x01000000u, 0x1eee4000u, 0x1fee7000u, 0x00119000u,
};
static const uint32_t kNkExt = 0x00f14880u;

static void test_measured_v0227_table(void)
{
	const NkWindowGuardPlan p = NkWindowGuardPlanFor(kV0227Banks, 4, kNkExt,
	                                                 0, 0x10000000u, 0x4000u);
	CHECK(p.valid);
	CHECK(p.banks_seen == 4);
	CHECK(p.hole_lo == 0x00eff000u);
	CHECK(p.hole_hi == 0x01000000u);
	/* 0x00eff000 is not 16 KiB aligned: its host page also holds published RAM
	 * [0x00efc000,0x00eff000), so it must stay UNGUARDED. */
	CHECK(p.guard_lo == 0x00f00000u);
	CHECK(p.guard_hi == 0x01000000u);
	/* Every watched #1882/#1151 NK word is inside the guarded interior. */
	const uint32_t watched[] = { 0x00f10000u, 0x00f14700u, 0x00f14758u, 0x00f1acb8u,
	                             0x00f1ad34u, 0x00f1ad88u, 0x00f1aefcu };
	for (unsigned i = 0; i < sizeof(watched) / sizeof(watched[0]); ++i)
		CHECK(watched[i] >= p.guard_lo && watched[i] < p.guard_hi);
	/* ...but the start of W2's buffer (0x00f0ff40) is too, and the page below
	 * the host-page edge is not. */
	CHECK(0x00f0ff40u >= p.guard_lo);
	CHECK(0x00eff000u < p.guard_lo);
}

static void test_qemu_oracle_table_same_hole(void)
{
	const NkWindowGuardPlan p = NkWindowGuardPlanFor(kQemu922Banks, 4, kNkExt,
	                                                 0, 0x20000000u, 0x4000u);
	CHECK(p.valid);
	CHECK(p.hole_lo == 0x00eff000u && p.hole_hi == 0x01000000u);
	/* With a 4 KiB host page the whole hole is guardable. */
	const NkWindowGuardPlan p4 = NkWindowGuardPlanFor(kQemu922Banks, 4, kNkExt,
	                                                  0, 0x20000000u, 0x1000u);
	CHECK(p4.valid && p4.guard_lo == 0x00eff000u && p4.guard_hi == 0x01000000u);
}

static void test_refusals(void)
{
	/* Our FORGE single bank [0,0x0fc00000) contains the vector: refuse, never guess. */
	const uint32_t forge[] = { 0x00000000u, 0x0fc00000u };
	NkWindowGuardPlan p = NkWindowGuardPlanFor(forge, 1, kNkExt, 0, 0x10000000u, 0x4000u);
	CHECK(!p.valid && p.refusal == NKWG_PLAN_VECTOR_IN_BANK);

	const uint32_t empty[52] = {};
	p = NkWindowGuardPlanFor(empty, 26, kNkExt, 0, 0x10000000u, 0x4000u);
	CHECK(!p.valid && p.refusal == NKWG_PLAN_NO_BANKS);

	p = NkWindowGuardPlanFor(kV0227Banks, 4, 0x50314ac0u, 0, 0x10000000u, 0x4000u);
	CHECK(!p.valid && p.refusal == NKWG_PLAN_VECTOR_OUTSIDE_RAM);

	/* A gap far larger than the ROM aperture is not the NK window. */
	const uint32_t wide[] = { 0x00000000u, 0x00100000u, 0x02000000u, 0x01000000u };
	p = NkWindowGuardPlanFor(wide, 2, 0x00800000u, 0, 0x10000000u, 0x4000u);
	CHECK(!p.valid && p.refusal == NKWG_PLAN_HOLE_TOO_LARGE);

	/* A 12 KiB hole straddling two 16 KiB host pages has no whole page. */
	const uint32_t tiny[] = { 0x00000000u, 0x00502000u, 0x00505000u, 0x00100000u };
	p = NkWindowGuardPlanFor(tiny, 2, 0x00503000u, 0, 0x10000000u, 0x4000u);
	CHECK(!p.valid && p.refusal == NKWG_PLAN_NO_WHOLE_HOST_PAGE);
	CHECK(p.hole_lo == 0x00502000u && p.hole_hi == 0x00505000u);

	/* Non-power-of-two host page is a caller bug: refuse. */
	p = NkWindowGuardPlanFor(kV0227Banks, 4, kNkExt, 0, 0x10000000u, 0x3000u);
	CHECK(!p.valid);

	/* Order of banks must not matter (the NK scan does not require sorting). */
	const uint32_t shuffled[] = {
		0x01184000u, 0x0ee7c000u, 0x00004000u, 0x00bfc000u,
		0x01000000u, 0x00181000u, 0x00e58000u, 0x000a7000u,
	};
	p = NkWindowGuardPlanFor(shuffled, 4, kNkExt, 0, 0x10000000u, 0x4000u);
	CHECK(p.valid && p.hole_lo == 0x00eff000u && p.hole_hi == 0x01000000u);
}

static void test_classification(void)
{
	const NkWindowGuardPlan p = NkWindowGuardPlanFor(kV0227Banks, 4, kNkExt,
	                                                 0, 0x10000000u, 0x4000u);
	const uint32_t alo = 0x68000000u, ahi = 0x68100000u;
	/* #1882 W2's writer block, storing onto the NK dispatch table: refused. */
	CHECK(NkWindowGuardClassify(p, 0x00f1ad88u, true, true, 0x000b7174u, alo, ahi)
	      == NKWG_REFUSE_FOREIGN);
	/* #1151's ROM BlockMove writer: refused (ROM is blue code, not the NK window). */
	CHECK(NkWindowGuardClassify(p, 0x00f1ad34u, true, true, 0x500f5108u, alo, ahi)
	      == NKWG_REFUSE_FOREIGN);
	/* The NanoKernel writing its own window: released. */
	CHECK(NkWindowGuardClassify(p, 0x00f1ad34u, true, true, 0x00f1aee8u, alo, ahi)
	      == NKWG_RELEASE_OWNER);
	/* Code inside the unguarded edge page is still the owner's (hole, not guard). */
	CHECK(NkWindowGuardClassify(p, 0x00f20000u, true, true, 0x00eff100u, alo, ahi)
	      == NKWG_RELEASE_OWNER);
	CHECK(NkWindowGuardClassify(p, 0x00f80000u, true, true, 0x6806e8c0u, alo, ahi)
	      == NKWG_RELEASE_ARENA);
	CHECK(NkWindowGuardClassify(p, 0x00f80000u, true, false, 0, alo, ahi)
	      == NKWG_RELEASE_UNATTRIBUTED);
	CHECK(NkWindowGuardClassify(p, 0x00f80000u, false, true, 0x000b7174u, alo, ahi)
	      == NKWG_RELEASE_HOST);
	/* Outside the protected interior (edge page, published RAM, invalid plan). */
	CHECK(NkWindowGuardClassify(p, 0x00eff800u, true, true, 0x000b7174u, alo, ahi)
	      == NKWG_OUTSIDE);
	CHECK(NkWindowGuardClassify(p, 0x01000000u, true, true, 0x000b7174u, alo, ahi)
	      == NKWG_OUTSIDE);
	NkWindowGuardPlan bad = p; bad.valid = false;
	CHECK(NkWindowGuardClassify(bad, 0x00f1ad88u, true, true, 0x000b7174u, alo, ahi)
	      == NKWG_OUTSIDE);
	/* No arena alias configured: an arena-looking PC is just foreign code. */
	CHECK(NkWindowGuardClassify(p, 0x00f80000u, true, true, 0x6806e8c0u, 0, 0)
	      == NKWG_REFUSE_FOREIGN);
}

int main(void)
{
	test_measured_v0227_table();
	test_qemu_oracle_table_same_hole();
	test_refusals();
	test_classification();
	if (g_fail) {
		fprintf(stderr, "test_nk_window_guard: FAIL\n");
		return 1;
	}
	printf("test_nk_window_guard: PASS\n");
	return 0;
}
