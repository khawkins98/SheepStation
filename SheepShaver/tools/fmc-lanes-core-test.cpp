/* #1621 S0: offline test of SheepShaver/src/include/fmc_lanes_core.h -- the
 * per-page lane counters, their drain, the split-view table, host frame
 * identity, the IBAT source test, the region boundaries and the zero rule.
 * Driven (and mutated) by tools/test_fmc_lanes_core.py.  Exit 0 = every check
 * passed; any failed check prints FAIL and exits 1. */
#include "fmc_lanes_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <map>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); g_fail = 1; } } while (0)

static void test_counts_and_drain(void)
{
	fmc::PageCounts pc = {};
	CHECK(pc.alloc());
	/* Pages spread over several host pages, including both ends of the space
	 * and the first cell after the header. */
	/* 1020 and 4092 are the FIRST cell of host page 1 on a 4 KiB and a 16 KiB
	 * host (cells start HEADER_BYTES into the mapping), where an off-by-one in
	 * the header offset would drop a count. */
	const uint32_t pages[] = { 0u, 1u, 3u, 1020u, 4092u, 4095u, 4096u, 0x68000u, 0x68fffu, 0xFFFFFu };
	const uint32_t reps[]  = { 7u, 1u, 2u, 19u,   23u,   3u,    5u,    11u,      13u,      17u };
	std::map<uint32_t, uint64_t> want;
	uint64_t want_total = 0;
	for (unsigned i = 0; i < sizeof(pages) / sizeof(pages[0]); ++i)
		for (uint32_t r = 0; r < reps[i]; ++r) {
			pc.note(pages[i]);
			++want[pages[i]];
			++want_total;
		}
	CHECK(*pc.total() == want_total);
	std::map<uint32_t, uint64_t> got;
	const uint64_t sum = fmc::drain(pc, [&](uint32_t p, uint32_t c) { got[p] += c; });
	CHECK(sum == want_total);
	CHECK(got == want);
	CHECK(pc.drained == *pc.total());
	/* Drained cells are zeroed: a second drain finds nothing. */
	std::map<uint32_t, uint64_t> again;
	CHECK(fmc::drain(pc, [&](uint32_t p, uint32_t c) { again[p] += c; }) == 0);
	CHECK(again.empty());
	/* A later epoch drains only the delta, and the running total still reconciles. */
	pc.note(0x68000u); pc.note(0x68000u); pc.note(42u);
	std::map<uint32_t, uint64_t> delta;
	CHECK(fmc::drain(pc, [&](uint32_t p, uint32_t c) { delta[p] += c; }) == 3);
	CHECK(delta[0x68000u] == 2 && delta[42u] == 1 && delta.size() == 2);
	CHECK(pc.drained == *pc.total());
	/* A touched page mincore() reports absent (compressed under host memory
	 * pressure; measured on #1621 S0 run L1) must still drain. */
	fmc::test_mincore_reports_nothing() = true;
	pc.note(7u); pc.note(0x9abcdu); pc.note(0x9abcdu);
	std::map<uint32_t, uint64_t> hidden;
	CHECK(fmc::drain(pc, [&](uint32_t p, uint32_t c) { hidden[p] += c; }) == 3);
	CHECK(hidden[7u] == 1 && hidden[0x9abcdu] == 2);
	CHECK(pc.drained == *pc.total());
	fmc::test_mincore_reports_nothing() = false;
	/* The emitted code bumps the SAME 64-bit total through cells-8: it must not
	 * overlap cell 0. */
	CHECK((uint8_t *)pc.total() + 8 <= (uint8_t *)&pc.cells[0]);
}

static void test_split(void)
{
	fmc::SplitTable t = {};
	CHECK(t.alloc());
	unsigned fl = 99; uint64_t fk = 0;
	CHECK(fmc::split_note(t, 5, 0xAA, 1, 1, &fl, &fk) == fmc::SPLIT_NONE);
	CHECK(fmc::split_note(t, 5, 0xAA, 2, 1, &fl, &fk) == fmc::SPLIT_NONE);
	CHECK(fmc::split_note(t, 5, 0xBB, 3, 1, &fl, &fk) == fmc::SPLIT_NEW);
	CHECK(fl == 1 && fk == 0xAA);
	CHECK(fmc::split_note(t, 5, 0xCC, 4, 1, &fl, &fk) == fmc::SPLIT_AGAIN);
	CHECK(t.e[5].lanes == ((1u << 1) | (1u << 2) | (1u << 3) | (1u << 4)));
	/* A new epoch forgets the old frame. */
	CHECK(fmc::split_note(t, 5, 0xBB, 3, 2, &fl, &fk) == fmc::SPLIT_NONE);
	CHECK(fmc::split_note(t, 5, 0xBB, 1, 2, &fl, &fk) == fmc::SPLIT_NONE);
	/* An unknown frame is never compared. */
	CHECK(fmc::split_note(t, 6, 0, 1, 2, &fl, &fk) == fmc::SPLIT_UNKNOWN_KEY);
	CHECK(fmc::split_note(t, 6, 0x11, 1, 2, &fl, &fk) == fmc::SPLIT_NONE);
	/* Independent pages do not interact. */
	CHECK(fmc::split_note(t, 7, 0x22, 1, 2, &fl, &fk) == fmc::SPLIT_NONE);
}

static void test_host_frame_key(void)
{
#if defined(__APPLE__) && defined(__MACH__)
	mach_vm_address_t a = 0;
	const mach_vm_size_t sz = 4 * 16384;
	CHECK(mach_vm_allocate(mach_task_self(), &a, sz, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
	memset((void *)(uintptr_t)a, 0x5a, sz);   /* materialise the object */
	mach_vm_address_t alias = 0;
	vm_prot_t cur = 0, mx = 0;
	CHECK(mach_vm_remap(mach_task_self(), &alias, sz, 0, VM_FLAGS_ANYWHERE, mach_task_self(), a,
	                    FALSE, &cur, &mx, VM_INHERIT_NONE) == KERN_SUCCESS);
	mach_vm_address_t other = 0;
	CHECK(mach_vm_allocate(mach_task_self(), &other, sz, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
	memset((void *)(uintptr_t)other, 0x33, sz);
	const uint64_t k0 = fmc::host_frame_key((void *)(uintptr_t)(a + 0x1000));
	const uint64_t k1 = fmc::host_frame_key((void *)(uintptr_t)(alias + 0x1000));
	const uint64_t k2 = fmc::host_frame_key((void *)(uintptr_t)(a + 0x2000));
	const uint64_t k3 = fmc::host_frame_key((void *)(uintptr_t)(other + 0x1000));
	const uint64_t k4 = fmc::host_frame_key((void *)(uintptr_t)(a + 0x1ff8));   /* same 4K frame as k0 */
	CHECK(k0 != 0 && k1 != 0 && k2 != 0 && k3 != 0);
	CHECK(k0 == k1);   /* a copy=FALSE alias IS the same storage */
	CHECK(k0 != k2);   /* the next 4 KiB is a different frame */
	CHECK(k0 != k3);   /* a separate allocation is different storage */
	CHECK(k0 == k4);
	/* Cache: the same answer, one kernel query per host page per epoch. */
	static fmc::FrameKeyCache c;
	memset(&c, 0, sizeof(c));
	CHECK(c.lookup((void *)(uintptr_t)(alias + 0x1000), 1) == k0);
	CHECK(c.lookup((void *)(uintptr_t)(alias + 0x1004), 1) == k0);
	CHECK(c.misses == 1 && c.queries == 2);
	CHECK(c.lookup((void *)(uintptr_t)(alias + 0x1000), 2) == k0 && c.misses == 2);
	/* An unmapped address has no key. */
	mach_vm_deallocate(mach_task_self(), other, sz);
	CHECK(fmc::host_frame_key((void *)(uintptr_t)(other + 0x1000)) == 0 ||
	      fmc::host_frame_key((void *)(uintptr_t)(other + 0x1000)) != k3);
	mach_vm_deallocate(mach_task_self(), alias, sz);
	mach_vm_deallocate(mach_task_self(), a, sz);
#endif
}

static void test_ibat(void)
{
	uint32_t bat[16] = {0};
	/* IBAT1: 0x68000000, 1 MiB (BL=0x7), Vs, -> 0x00f00000 (the emulator image's DBAT shape). */
	bat[2] = 0x68000000u | (0x7u << 2) | 2u;
	bat[3] = 0x00f00000u | 0x2u;
	uint32_t pa = 0;
	CHECK(fmc::ibat_hit(bat, 0x68012345u, &pa) && pa == 0x00f12345u);
	CHECK(fmc::ibat_hit(bat, 0x680fffffu, &pa) && pa == 0x00ffffffu);
	CHECK(!fmc::ibat_hit(bat, 0x68100000u, &pa));
	CHECK(!fmc::ibat_hit(bat, 0x67ffffffu, &pa));
	/* Invalid (Vs=Vp=0) never matches. */
	bat[2] &= ~3u;
	CHECK(!fmc::ibat_hit(bat, 0x68012345u, &pa));
	/* A 128 KiB block (BL=0). */
	uint32_t b2[16] = {0};
	b2[0] = 0x00000000u | 2u; b2[1] = 0x00100000u;
	CHECK(fmc::ibat_hit(b2, 0x0001fffcu, &pa) && pa == 0x0011fffcu);
	CHECK(!fmc::ibat_hit(b2, 0x00020000u, &pa));
}

static void test_regions(void)
{
	const uint64_t top = 0x10000000u;
	CHECK(fmc::region_of(0x00000000u, top) == fmc::REG_LOW);
	CHECK(fmc::region_of(0x00efe000u, top) == fmc::REG_LOW);
	CHECK(fmc::region_of(0x00eff000u, top) == fmc::REG_NKWIN);
	CHECK(fmc::region_of(0x00fff000u, top) == fmc::REG_NKWIN);
	CHECK(fmc::region_of(0x01000000u, top) == fmc::REG_RAM);
	CHECK(fmc::region_of(0x0fbff000u, top) == fmc::REG_RAM);
	CHECK(fmc::region_of(0x0fc00000u, top) == fmc::REG_RAMTOP);
	CHECK(fmc::region_of(0x10000000u, top) == fmc::REG_ABOVE_RAM);
	CHECK(fmc::region_of(0x3ffff000u, top) == fmc::REG_ABOVE_RAM);
	CHECK(fmc::region_of(0x68000000u, top) == fmc::REG_OTHER);
}

static void test_zero_rule(void)
{
	char b[32];
	CHECK(fmc::zero_rule(0, true, true, false) == fmc::UNMEASURED_NO_TRAFFIC);
	CHECK(fmc::zero_rule(5, false, true, false) == fmc::UNMEASURED_DECODER);
	CHECK(fmc::zero_rule(5, true, false, false) == fmc::UNMEASURED_NO_WITNESS);
	CHECK(fmc::zero_rule(5, true, true, true) == fmc::UNMEASURED_BUDGET);
	CHECK(fmc::zero_rule(5, true, true, false) == fmc::MEASURED);
	CHECK(strcmp(fmc::count_text(b, sizeof b, 0, fmc::MEASURED), "0") == 0);
	CHECK(strcmp(fmc::count_text(b, sizeof b, 0, fmc::UNMEASURED_NO_WITNESS), "UNMEASURED") == 0);
	CHECK(strcmp(fmc::count_text(b, sizeof b, 9, fmc::UNMEASURED_NO_TRAFFIC), "9") == 0);
	CHECK(strcmp(fmc::reconcile(3, 3), "MATCH") == 0);
	CHECK(strcmp(fmc::reconcile(3, 4), "MISMATCH") == 0);
}

/* The known-answer anchors that witness each lane (#1621 S0 lane controls). */
static void test_anchors(void)
{
	using namespace fmc;
	unsigned ag = 0, co = 0;
	/* page 0 -> 0x4000 agrees with PAGE0 only; any other answer contradicts it. */
	anchor_eval(0u, CLS_REMAP, SRC_PAGELIST, 0x4000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == (1u << ANCHOR_PAGE0) && co == 0);
	anchor_eval(0u, CLS_IDENTITY, SRC_PAGELIST, 0u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == 0 && co == (1u << ANCHOR_PAGE0));
	/* low: +0x4000 from the list or a PTE agrees; identity, another shift, a BAT
	 * source or NONRESIDENT contradicts. */
	anchor_eval(0x00084000u, CLS_REMAP, SRC_PAGELIST, 0x00088000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == (1u << ANCHOR_LOW_SHIFT) && co == 0);
	anchor_eval(0x00bfb000u, CLS_REMAP, SRC_PTE, 0x00bff000u, PL_FRAME, 0x00bff000u, &ag, &co);
	CHECK(ag == ((1u << ANCHOR_LOW_SHIFT) | (1u << ANCHOR_PTE_PL)) && co == 0);
	anchor_eval(0x00084000u, CLS_IDENTITY, SRC_PAGELIST, 0x00084000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == 0 && co == (1u << ANCHOR_LOW_SHIFT));
	anchor_eval(0x00084000u, CLS_REMAP, SRC_PAGELIST, 0x00089000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(co == (1u << ANCHOR_LOW_SHIFT));
	anchor_eval(0x00084000u, CLS_REMAP, SRC_BAT, 0x00088000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(co == (1u << ANCHOR_LOW_SHIFT));
	anchor_eval(0x00084000u, CLS_NONRESIDENT, SRC_NONE, 0, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(co == (1u << ANCHOR_LOW_SHIFT));
	/* The low domain ends where the bank table's first gap moves the shift. */
	anchor_eval(0x00bfc000u, CLS_REMAP, SRC_PAGELIST, 0x00e58000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == 0 && co == 0);
	/* UNDECIDABLE is never a contradiction. */
	anchor_eval(0x00084000u, CLS_UNDECIDABLE, SRC_NONE, 0, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == 0 && co == 0);
	/* arena image through its BAT to 0x00f00000 + offset. */
	anchor_eval(0x6806d000u, CLS_REMAP, SRC_BAT, 0x00f6d000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == (1u << ANCHOR_ARENA_BAT) && co == 0);
	anchor_eval(0x680ff000u, CLS_REMAP, SRC_BAT, 0x00fff000u, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == (1u << ANCHOR_ARENA_BAT));
	anchor_eval(0x6806d000u, CLS_REMAP, SRC_PTE, 0x00f6d000u, PL_UNCOVERED, 0, &ag, &co);
	CHECK(co == (1u << ANCHOR_ARENA_BAT));
	anchor_eval(0x68100000u, CLS_UNMAPPED, SRC_NONE, 0, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == 0 && co == 0);
	/* the forge pages are UNMAPPED. */
	anchor_eval(0x68fff000u, CLS_UNMAPPED, SRC_NONE, 0, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == (1u << ANCHOR_FORGE) && co == 0);
	anchor_eval(0x68ff4000u, CLS_REMAP, SRC_PTE, 0x00001000u, PL_UNCOVERED, 0, &ag, &co);
	CHECK(co == (1u << ANCHOR_FORGE));
	anchor_eval(0x68ff3000u, CLS_UNMAPPED, SRC_NONE, 0, PL_UNDECIDABLE, 0, &ag, &co);
	CHECK(ag == 0 && co == 0);
	/* PTE_PL: a PTE frame must equal the resident page-list frame. */
	anchor_eval(0x102d5000u, CLS_REMAP, SRC_PTE, 0x089a2000u, PL_FRAME, 0x089a2000u, &ag, &co);
	CHECK(ag == (1u << ANCHOR_PTE_PL) && co == 0);
	anchor_eval(0x102d5000u, CLS_REMAP, SRC_PTE, 0x089a2000u, PL_FRAME, 0x089a3000u, &ag, &co);
	CHECK(ag == 0 && co == (1u << ANCHOR_PTE_PL));
	anchor_eval(0x102d5000u, CLS_REMAP, SRC_PTE, 0x089a2000u, PL_NONRESIDENT, 0, &ag, &co);
	CHECK(ag == 0 && co == 0);
	anchor_eval(0x102d5000u, CLS_REMAP, SRC_PAGELIST, 0x089a2000u, PL_FRAME, 0x089a3000u, &ag, &co);
	CHECK(ag == 0 && co == 0);
	/* The witness: most agreements among anchors with no contradiction. */
	uint64_t a[ANCHORS] = {0}, c[ANCHORS] = {0};
	CHECK(anchor_witness(a, c) == -1);
	a[ANCHOR_LOW_SHIFT] = 5; c[ANCHOR_LOW_SHIFT] = 1;
	CHECK(anchor_witness(a, c) == -1);             /* a contradicted anchor never witnesses */
	a[ANCHOR_FORGE] = 2;
	CHECK(anchor_witness(a, c) == ANCHOR_FORGE);
	a[ANCHOR_PAGE0] = 9;
	CHECK(anchor_witness(a, c) == ANCHOR_PAGE0);
	CHECK(strcmp(anchor_name(ANCHOR_PTE_PL), "pte_pl") == 0);
}

static void test_pair_snap(void)
{
	fmc::PairSnap s = {};
	CHECK(strcmp(s.verdict(), "NEVER-RAN") == 0);
	s.take(10, 10, 1);
	s.take(20, 20, 2);
	CHECK(strcmp(s.verdict(), "MATCH") == 0 && s.checks == 2 && s.last_a == 20 && s.last_t_ms == 2);
	s.take(30, 31, 3);
	s.take(40, 42, 4);
	CHECK(strcmp(s.verdict(), "MISMATCH") == 0 && s.mismatches == 2);
	CHECK(s.bad_a == 30 && s.bad_b == 31 && s.bad_t_ms == 3);   /* the FIRST mismatch is kept */
}

int main(void)
{
	test_anchors();
	test_pair_snap();
	test_counts_and_drain();
	test_split();
	test_host_frame_key();
	test_ibat();
	test_regions();
	test_zero_rule();
	if (g_fail)
		return 1;
	printf("fmc-lanes-core: all checks passed\n");
	return 0;
}
