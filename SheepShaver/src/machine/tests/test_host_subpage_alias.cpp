/* #2041: the sub-host-page alias guard.
 *
 * Part 1 (portable): the planner's arithmetic, including the measured IRP layout and
 * the wrong-sibling layout seen in retained FAULT runs.
 * Part 2 (portable): the collateral predicate the interpreter and ijit route by.
 * Part 3 (macOS): the KERNEL behaviour the guard exists for -- a raw 4 KiB
 * mach_vm_remap on a 16 KiB host widens silently -- and the guarded remap's
 * receipts and effects: REFUSED issues no remap and leaves the destination intact,
 * WIDENED shares the collateral it names, GUARD-OFF reproduces the old behaviour.
 * If Part 3's kernel pin fails, the host kernel changed how it rounds a sub-page
 * remap; re-derive #2041 before touching the guard.
 */
#include "../../include/host_subpage_alias.h"
#include "../../include/vm_irp_aperture.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } ++checks; } while (0)

static int test_planner(void)
{
	const uint64_t NATMEM = 0x400000000000ull, EMU = 0x440000000000ull;
	/* The default-armed IRP alias on the measured layout: dst 68ff4000 <- src 0fdf4000. */
	const uint64_t dst = EMU + 0x68ff4000u, src = NATMEM + 0x0fdf4000u;
	NsSubpageAliasPlan p = NsSubpageAliasPlanFor(src, dst, 0x1000, 0x4000, false);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_REFUSE && p.reason == NS_SUBPAGE_ALIAS_SUBPAGE_SIZE);
	p = NsSubpageAliasPlanFor(src, dst, 0x1000, 0x4000, true);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_WIDEN);
	CHECK(p.dst == dst && p.src == src && p.size == 0x4000);
	CHECK(p.pre_lo == dst && p.req_dst == dst);                   /* no collateral below */
	CHECK(p.req_end == dst + 0x1000 && p.post_hi == dst + 0x4000); /* 3 pages above */
	/* The same request on a 4 KiB host is exact. */
	p = NsSubpageAliasPlanFor(src, dst, 0x1000, 0x1000, false);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_EXACT && p.size == 0x1000);
	/* The wrong-sibling layout from the 09-16/17 FAULT runs: dst 5fffe000 (granule
	 * offset 0x2000) <- src 0fdf4000 (offset 0).  Widening would pair the request
	 * with src 0fdf6000: refused even when widening is admitted. */
	p = NsSubpageAliasPlanFor(NATMEM + 0x0fdf4000u, EMU + 0x5fffe000u, 0x1000, 0x4000, true);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_REFUSE && p.reason == NS_SUBPAGE_ALIAS_OFFSET_MISMATCH);
	/* The v02.13 legacy InfoRecord layout (i2041-v0213-smoke): public page 5fffe000
	 * <- live KDP 0fefe000, both at granule offset 0x2000.  Without widening it is
	 * refused (that arm SIGSEGVed at 4.9 s); the site now admits WIDEN bounded to the
	 * one granule [5fffc000,60000000), in BOTH views, which fits. */
	p = NsSubpageAliasPlanFor(NATMEM + 0x0fefe000u, NATMEM + 0x5fffe000u, 0x1000, 0x4000, false);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_REFUSE && p.reason == NS_SUBPAGE_ALIAS_SUBPAGE_SIZE);
	for (int view = 0; view < 2; ++view) {
		const uint64_t base = view ? EMU : NATMEM;
		p = NsSubpageAliasPlanFor(NATMEM + 0x0fefe000u, base + 0x5fffe000u, 0x1000, 0x4000, true);
		CHECK(p.verdict == NS_SUBPAGE_ALIAS_WIDEN);
		CHECK(p.dst == base + 0x5fffc000u && p.src == NATMEM + 0x0fefc000u && p.size == 0x4000);
		CHECK(p.pre_lo == base + 0x5fffc000u && p.req_dst == base + 0x5fffe000u);
		CHECK(p.req_end == base + 0x5ffff000u && p.post_hi == base + 0x60000000u);
		CHECK(NsSubpageAliasPlanFitsGuestWindow(p, 0x5fffe000u, base + 0x5fffe000u,
		                                        0x5fffc000u, 0x60000000u));
		/* A window narrower than the granule refuses. */
		CHECK(!NsSubpageAliasPlanFitsGuestWindow(p, 0x5fffe000u, base + 0x5fffe000u,
		                                         0x5fffe000u, 0x60000000u));
	}
	/* A v02.13-like layout whose live KDP sat at a different granule offset would
	 * be the wrong sibling: refused even with widening admitted. */
	p = NsSubpageAliasPlanFor(NATMEM + 0x0fefc000u, NATMEM + 0x5fffe000u, 0x1000, 0x4000, true);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_REFUSE && p.reason == NS_SUBPAGE_ALIAS_OFFSET_MISMATCH);
	CHECK(!NsSubpageAliasPlanFitsGuestWindow(p, 0x5fffe000u, NATMEM + 0x5fffe000u, 0, 0xffffffffu));
	/* EXACT always fits (4 KiB host). */
	p = NsSubpageAliasPlanFor(NATMEM + 0x0fefe000u, NATMEM + 0x5fffe000u, 0x1000, 0x1000, true);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_EXACT &&
	      NsSubpageAliasPlanFitsGuestWindow(p, 0x5fffe000u, NATMEM + 0x5fffe000u, 0x5fffc000u, 0x60000000u));
	/* Mid-granule request with equal offsets: collateral on both sides. */
	p = NsSubpageAliasPlanFor(0x10000 + 0x2000, 0x40000 + 0x2000, 0x1000, 0x4000, true);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_WIDEN && p.dst == 0x40000 && p.src == 0x10000);
	CHECK(p.pre_lo == 0x40000 && p.req_dst == 0x42000 && p.req_end == 0x43000 && p.post_hi == 0x44000);
	/* A host-page-sized but misaligned request. */
	p = NsSubpageAliasPlanFor(0x11000, 0x41000, 0x4000, 0x4000, false);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_REFUSE && p.reason == NS_SUBPAGE_ALIAS_MISALIGNED);
	p = NsSubpageAliasPlanFor(0x11000, 0x41000, 0x4000, 0x4000, true);
	CHECK(p.verdict == NS_SUBPAGE_ALIAS_WIDEN && p.dst == 0x40000 && p.size == 0x8000);
	/* Degenerate inputs fail closed. */
	CHECK(NsSubpageAliasPlanFor(0, 0, 0x1000, 0, true).reason == NS_SUBPAGE_ALIAS_BAD_HOST_PAGE);
	CHECK(NsSubpageAliasPlanFor(0, 0, 0x1000, 0x3000, true).reason == NS_SUBPAGE_ALIAS_BAD_HOST_PAGE);
	CHECK(NsSubpageAliasPlanFor(0, 0, 0, 0x4000, true).reason == NS_SUBPAGE_ALIAS_ZERO_SIZE);
	CHECK(NsSubpageAliasPlanFor(~0ull - 0x800, 0, 0x1000, 0x4000, true).reason == NS_SUBPAGE_ALIAS_WRAP);
	CHECK(NsSubpageAliasPlanFor(0x2000, ~0ull - 0x1fff, 0x1000, 0x4000, true).reason == NS_SUBPAGE_ALIAS_WRAP);
	return 0;
}

static int test_collateral_predicate(void)
{
	NsVmAliasCollateral c = {};
	CHECK(!NsVmAliasCollateralContains(c, 0x68ff6080u, 4));       /* unpublished */
	c.lo = 0x68ff4000u; c.hi = 0x68ff8000u; c.req_lo = 0x68ff4000u; c.req_hi = 0x68ff5000u;
	CHECK(NsVmAliasCollateralContains(c, 0x68ff6080u, 4));        /* table[0] word */
	CHECK(NsVmAliasCollateralContains(c, 0x68ff5800u, 4));        /* MM pool base */
	CHECK(NsVmAliasCollateralContains(c, 0x68ff5000u, 1));        /* first collateral byte */
	CHECK(NsVmAliasCollateralContains(c, 0x68ff7ffcu, 4));        /* last word */
	CHECK(!NsVmAliasCollateralContains(c, 0x68ff4f28u, 4));       /* requested IRP page */
	CHECK(!NsVmAliasCollateralContains(c, 0x68ff4ffeu, 4));       /* straddles IRP/collateral */
	CHECK(!NsVmAliasCollateralContains(c, 0x68ff7ffeu, 4));       /* straddles the granule end */
	CHECK(!NsVmAliasCollateralContains(c, 0x68ff8000u, 4));       /* past the granule */
	CHECK(!NsVmAliasCollateralContains(c, 0x68ff6080u, 0));
	CHECK(!NsVmAliasCollateralContains(c, 0xfffffffeu, 4));
	return 0;
}

#if defined(__APPLE__)
static bool file_contains(FILE *f, const char *needle, unsigned *count)
{
	char buf[8192];
	fflush(f);
	rewind(f);
	const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = 0;
	unsigned c = 0;
	for (const char *p = buf; (p = strstr(p, needle)) != NULL; p += strlen(needle))
		++c;
	if (count) *count = c;
	fseek(f, 0, SEEK_END);
	return c != 0;
}

/* Fill each 4 KiB page of a 64 KiB region with (tag << 8 | page index). */
static void fill(mach_vm_address_t base, uint32_t tag)
{
	for (unsigned pg = 0; pg < 16; ++pg)
		for (unsigned w = 0; w < 0x1000 / 4; ++w)
			((volatile uint32_t *)(uintptr_t)(base + pg * 0x1000))[w] = (tag << 8) | pg;
}
static uint32_t word(mach_vm_address_t base, unsigned page)
{
	return *(volatile uint32_t *)(uintptr_t)(base + page * 0x1000u + 0x10u);
}

static int fresh(mach_vm_address_t *src, mach_vm_address_t *dst)
{
	*src = 0; *dst = 0;
	CHECK(mach_vm_allocate(mach_task_self(), src, 0x10000, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
	CHECK(mach_vm_allocate(mach_task_self(), dst, 0x10000, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
	CHECK(((*src | *dst) & 0x3fffu) == 0 || getpagesize() == 0x1000);
	fill(*src, 0x5a);
	fill(*dst, 0xd0);
	return 0;
}
static void release(mach_vm_address_t src, mach_vm_address_t dst)
{
	mach_vm_deallocate(mach_task_self(), src, 0x10000);
	mach_vm_deallocate(mach_task_self(), dst, 0x10000);
}

static int test_kernel_and_guard(void)
{
	const uint64_t hp = (uint64_t)getpagesize();
	mach_vm_address_t src, dst;
	printf("test_host_subpage_alias: host_page=0x%llx\n", (unsigned long long)hp);

	/* ---- The kernel pin: a raw 4 KiB remap at page 1 of each region. ---- */
	if (fresh(&src, &dst)) return 1;
	{
		mach_vm_address_t d = dst + 0x1000;
		vm_prot_t cur = 0, mx = 0;
		const kern_return_t kr = mach_vm_remap(mach_task_self(), &d, 0x1000, 0,
			VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), src + 0x1000, FALSE,
			&cur, &mx, VM_INHERIT_NONE);
		CHECK(kr == KERN_SUCCESS);
		if (hp == 0x4000) {
			/* Measured on macOS 27 (#2041): destination returned rounded down, and the
			 * whole 16 KiB granule is shared -- pages 0..3, not just page 1. */
			CHECK(d == dst);
			for (unsigned pg = 0; pg < 4; ++pg)
				CHECK(word(dst, pg) == ((0x5au << 8) | pg));
			CHECK(word(dst, 4) == ((0xd0u << 8) | 4));        /* next granule untouched */
		} else {
			CHECK(d == dst + 0x1000);
			CHECK(word(dst, 1) == ((0x5au << 8) | 1));
			CHECK(word(dst, 0) == ((0xd0u << 8) | 0) && word(dst, 2) == ((0xd0u << 8) | 2));
		}
	}
	release(src, dst);

	FILE *log_f = tmpfile();
	CHECK(log_f != NULL);
	NsAliasReceiptLog log = {};
	unsigned n = 0;

	/* ---- REFUSED: no widening admitted. ---- */
	if (fresh(&src, &dst)) return 1;
	{
		NsSubpageAliasPlan plan;
		kern_return_t kr = KERN_SUCCESS;
		const NsAliasRemapOutcome o = NsAliasRemapGuarded(log_f, &log, true, hp,
			"t-refuse", 0x68ff5000u, dst + 0x1000, 0x0fdf5000u, src + 0x1000, 0x1000,
			false, 0, 0, &plan, &kr);
		if (hp == 0x4000) {
			CHECK(o == NS_ALIAS_REFUSED && kr == KERN_INVALID_ARGUMENT);
			for (unsigned pg = 0; pg < 16; ++pg)                /* destination intact */
				CHECK(word(dst, pg) == ((0xd0u << 8) | pg));
			CHECK(file_contains(log_f, "[ALIAS-SUBPAGE] REFUSED site=t-refuse dst=68ff5000 "
			                          "src=0fdf5000 size=0x1000 host_page=0x4000 "
			                          "reason=size-below-host-page -- no mach_vm_remap issued", &n));
			CHECK(n == 1);
			/* A re-entry does not repeat the receipt. */
			(void)NsAliasRemapGuarded(log_f, &log, true, hp, "t-refuse", 0x68ff5000u,
				dst + 0x1000, 0x0fdf5000u, src + 0x1000, 0x1000, false, 0, 0, NULL, NULL);
			CHECK(file_contains(log_f, "site=t-refuse", &n) && n == 1);
		} else {
			CHECK(o == NS_ALIAS_REMAPPED && plan.verdict == NS_SUBPAGE_ALIAS_EXACT);
			CHECK(file_contains(log_f, "[ALIAS-SUBPAGE] EXACT site=t-refuse", NULL));
		}
	}
	release(src, dst);

	/* ---- REFUSED: wrong sibling, even with widening admitted. ---- */
	if (fresh(&src, &dst)) return 1;
	if (hp == 0x4000) {
		const NsAliasRemapOutcome o = NsAliasRemapGuarded(log_f, &log, true, hp,
			"t-sibling", 0x5fffe000u, dst + 0x2000, 0x0fdf4000u, src, 0x1000,
			true, 0x5fff0000u, 0x60000000u, NULL, NULL);
		CHECK(o == NS_ALIAS_REFUSED);
		for (unsigned pg = 0; pg < 16; ++pg)
			CHECK(word(dst, pg) == ((0xd0u << 8) | pg));
		CHECK(file_contains(log_f, "site=t-sibling dst=5fffe000 src=0fdf4000 size=0x1000 "
		                          "host_page=0x4000 reason=in-page-offset-mismatch(wrong-sibling)", NULL));
	}
	release(src, dst);

	/* ---- REFUSED: widened range leaves the admitted window. ---- */
	if (fresh(&src, &dst)) return 1;
	if (hp == 0x4000) {
		const NsAliasRemapOutcome o = NsAliasRemapGuarded(log_f, &log, true, hp,
			"t-window", 0x68ff4000u, dst, 0x0fdf4000u, src, 0x1000,
			true, 0x68ff4000u, 0x68ff6000u, NULL, NULL);
		CHECK(o == NS_ALIAS_REFUSED);
		CHECK(word(dst, 0) == ((0xd0u << 8) | 0));
		CHECK(file_contains(log_f, "site=t-window dst=68ff4000 src=0fdf4000 size=0x1000 "
		                          "host_page=0x4000 reason=widened-range-outside-admitted-window", NULL));
	}
	release(src, dst);

	/* ---- WIDENED: the IRP shape, admitted; the collateral is really shared. ---- */
	if (fresh(&src, &dst)) return 1;
	{
		NsSubpageAliasPlan plan;
		const NsAliasRemapOutcome o = NsAliasRemapGuarded(log_f, &log, true, hp,
			"t-widen", 0x68ff4000u, dst, 0x0fdf4000u, src, 0x1000,
			true, 0x68ff4000u, 0x68ffc000u, &plan, NULL);
		CHECK(o == NS_ALIAS_REMAPPED);
		CHECK(word(dst, 0) == ((0x5au << 8) | 0));
		if (hp == 0x4000) {
			CHECK(plan.verdict == NS_SUBPAGE_ALIAS_WIDEN && plan.size == 0x4000);
			for (unsigned pg = 1; pg < 4; ++pg)
				CHECK(word(dst, pg) == ((0x5au << 8) | pg));
			CHECK(word(dst, 4) == ((0xd0u << 8) | 4));
			CHECK(file_contains(log_f, "[ALIAS-SUBPAGE] WIDENED site=t-widen "
			                          "requested=[68ff4000,68ff5000)<-0fdf4000 "
			                          "mapped=[68ff4000,68ff8000)<-0fdf4000 host_page=0x4000 "
			                          "collateral=[68ff4000,68ff4000)+[68ff5000,68ff8000) "
			                          "admitted=[68ff4000,68ffc000)", NULL));
		} else {
			CHECK(plan.verdict == NS_SUBPAGE_ALIAS_EXACT);
			CHECK(word(dst, 1) == ((0xd0u << 8) | 1));
		}
	}
	release(src, dst);

	/* ---- WIDENED in BOTH views (the v02.13 InfoRecord shape): request at granule
	 * offset 0x2000 in two destinations; both see the same live source bytes, so the
	 * collateral is coherent across views. ---- */
	if (hp == 0x4000) {
		mach_vm_address_t dst2 = 0;
		if (fresh(&src, &dst)) return 1;
		CHECK(mach_vm_allocate(mach_task_self(), &dst2, 0x10000, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
		fill(dst2, 0xe0);
		const NsAliasRemapOutcome a = NsAliasRemapGuarded(log_f, &log, true, hp,
			"t-v0213-ppc", 0x5fffe000u, dst + 0x2000, 0x0fefe000u, src + 0x2000, 0x1000,
			true, 0x5fffc000u, 0x60000000u, NULL, NULL);
		const NsAliasRemapOutcome b = NsAliasRemapGuarded(log_f, &log, true, hp,
			"t-v0213-emu", 0x5fffe000u, dst2 + 0x2000, 0x0fefe000u, src + 0x2000, 0x1000,
			true, 0x5fffc000u, 0x60000000u, NULL, NULL);
		CHECK(a == NS_ALIAS_REMAPPED && b == NS_ALIAS_REMAPPED);
		for (unsigned pg = 0; pg < 4; ++pg) {
			CHECK(word(dst, pg) == ((0x5au << 8) | pg));
			CHECK(word(dst2, pg) == word(dst, pg));             /* one view of the granule */
		}
		*(volatile uint32_t *)(uintptr_t)(dst + 0x3010) = 0xfeedf00d;   /* collateral write */
		CHECK(word(dst2, 3) == 0xfeedf00du && word(src, 3) == 0xfeedf00du);
		CHECK(file_contains(log_f, "[ALIAS-SUBPAGE] WIDENED site=t-v0213-ppc "
		                          "requested=[5fffe000,5ffff000)<-0fefe000 "
		                          "mapped=[5fffc000,60000000)<-0fefc000 host_page=0x4000 "
		                          "collateral=[5fffc000,5fffe000)+[5ffff000,60000000) "
		                          "admitted=[5fffc000,60000000)", NULL));
		mach_vm_deallocate(mach_task_self(), dst2, 0x10000);
		release(src, dst);
	}

	/* ---- GUARD-OFF: pre-#2041 behaviour, remap issued as requested. ---- */
	if (fresh(&src, &dst)) return 1;
	{
		const NsAliasRemapOutcome o = NsAliasRemapGuarded(log_f, &log, false, hp,
			"t-off", 0x68ff5000u, dst + 0x1000, 0x0fdf5000u, src + 0x1000, 0x1000,
			false, 0, 0, NULL, NULL);
		CHECK(o == NS_ALIAS_REMAPPED);
		CHECK(word(dst, 1) == ((0x5au << 8) | 1));
		if (hp == 0x4000)
			CHECK(word(dst, 0) == ((0x5au << 8) | 0));   /* the kernel widened it */
		CHECK(file_contains(log_f, "[ALIAS-SUBPAGE] GUARD-OFF site=t-off dst=68ff5000 "
		                          "src=0fdf5000 size=0x1000", NULL));
	}
	release(src, dst);
	fclose(log_f);
	return 0;
}
#endif

int main()
{
	if (test_planner() || test_collateral_predicate())
		return 1;
#if defined(__APPLE__)
	if (test_kernel_and_guard())
		return 1;
#else
	printf("test_host_subpage_alias: kernel pin UNMEASURED (not a Mach host)\n");
#endif
	printf("test_host_subpage_alias: PASS (%u checks)\n", checks);
	return 0;
}
