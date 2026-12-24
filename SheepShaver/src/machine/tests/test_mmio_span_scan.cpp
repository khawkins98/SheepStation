/*
 *  test_mmio_span_scan.cpp - differential + timing test for the span-at-a-time
 *  MMIO region lookup (#1151 AY).
 *
 *  Build/run: make -C SheepShaver/src/machine test_mmio_span_scan && ./test_mmio_span_scan
 *  Run twice: once bare (legacy per-byte path armed) and once with
 *  NS_MMIO_SPAN_FAST=1, so BOTH branches of the gated public helpers execute.
 *
 *  The differential core does not depend on the env gate: it calls the two
 *  implementations directly through their _for_test entry points and requires
 *  them to agree on EVERY span in an exhaustive sweep over an adversarial
 *  registry (nesting, exact-duplicate ranges that exercise the index tie-break,
 *  adjacency, holes, address 0, and the 2^32 top edge).
 */
#include "mmio_bus.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int n_pass = 0;
static int n_fail = 0;
#define CHECK(msg, cond) do { \
	if (cond) n_pass++; \
	else { n_fail++; fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); } \
} while (0)

static uint64_t dev_read(void *, uint32_t, unsigned) { return 0; }
static void dev_write(void *, uint32_t, unsigned, uint64_t) {}
static const MMIODevice dev = { "span-test", 0, dev_read, dev_write, 0 };

struct Layout { uint32_t base, size; };

/* Nested-or-disjoint (registration forbids partial overlap). Ordered so
 * containers register before the regions nested inside them, and so index 4/5
 * are an exact duplicate pair -- the only way a size tie can decide an owner. */
static const Layout layout[] = {
	{ 0x10000000, 0x10000 },   // 0 container
	{ 0x10001000, 0x01000 },   // 1 nested
	{ 0x10001800, 0x00100 },   // 2 nested deeper
	{ 0x10001900, 0x00100 },   // 3 adjacent sibling of 2
	{ 0x10002000, 0x01000 },   // 4 nested, same size as 1
	{ 0x10002000, 0x01000 },   // 5 EXACT duplicate of 4 -> tie broken by index
	{ 0x10002040, 0x00004 },   // 6 tiny, inside the duplicate pair
	{ 0x1000FFFC, 0x00004 },   // 7 flush against the container's top edge
	{ 0x20000000, 0x00004 },   // 8 isolated tiny
	{ 0x20000004, 0x00004 },   // 9 adjacent to 8, different owner
	{ 0x00000000, 0x00100 },   // 10 at address zero
	{ 0xFFFFFF00, 0x00100 },   // 11 flush against the 2^32 top edge
	{ 0x30000000, 0x02000 },   // 12 container with a hole after it
	{ 0x30000100, 0x00001 },   // 13 single byte nested
	{ 0x30000101, 0x00001 },   // 14 single byte, adjacent
	{ 0x30001000, 0x00800 },   // 15 nested, ends mid-container
};
static const int n_layout = (int)(sizeof(layout) / sizeof(layout[0]));

/* Independent per-byte oracle written from the SPEC, not from either
 * implementation: smallest containing region wins, ties to the lowest index. */
static int oracle_owner_byte(uint32_t addr)
{
	int best = -1; uint32_t best_size = 0;
	for (int i = 0; i < n_layout; i++) {
		if ((uint64_t)addr - layout[i].base >= layout[i].size) continue;
		if (best < 0 || layout[i].size < best_size) { best = i; best_size = layout[i].size; }
	}
	return best;
}
static int oracle_owner_span(uint32_t addr, unsigned size)
{
	const int o = oracle_owner_byte(addr);
	for (unsigned i = 1; i < size; i++)
		if (oracle_owner_byte(addr + i) != o) return -2;
	return o;
}
static bool oracle_intersects(uint32_t addr, unsigned size)
{
	for (unsigned i = 0; i < size; i++)
		if (oracle_owner_byte(addr + i) >= 0) return true;
	return false;
}

/* Addresses worth probing: every region edge, plus a small neighbourhood. */
static uint32_t probes[8 * 16 * 4];
static int n_probes = 0;
static void add_probe(uint64_t a)
{
	if (a > 0xFFFFFFFFull) return;
	for (int i = 0; i < n_probes; i++) if (probes[i] == (uint32_t)a) return;
	probes[n_probes++] = (uint32_t)a;
}

int main()
{
	const bool fast_env = getenv("NS_MMIO_SPAN_FAST") &&
	                      getenv("NS_MMIO_SPAN_FAST")[0] &&
	                      getenv("NS_MMIO_SPAN_FAST")[0] != '0';

	for (int i = 0; i < n_layout; i++)
		CHECK("register", MMIOBusRegister(layout[i].base, layout[i].size,
		                                  MMIO_TRAPPED, &dev));
	MMIOBusActivate();
	CHECK("bus active", mmio_bus_active);

	/* Positive control: the registry really is populated and nested lookup
	 * really does prefer the more specific owner. Without this, every "the two
	 * agree" result below could be two agreeing empty scans. */
	CHECK("control: container owns a plain byte", MMIOBusLookup(0x1000F000) == 0);
	CHECK("control: nested beats container", MMIOBusLookup(0x10001820) == 2);
	CHECK("control: duplicate tie goes to lowest index", MMIOBusLookup(0x10002100) == 4);
	CHECK("control: hole is unowned", MMIOBusLookup(0x40000000) < 0);

	for (int i = 0; i < n_layout; i++) {
		for (int d = -4; d <= 4; d++) {
			add_probe((int64_t)layout[i].base + d);
			add_probe((int64_t)layout[i].base + layout[i].size + d);
		}
	}
	add_probe(0x40000000); add_probe(0xFFFFFFF0);

	/* Exhaustive differential sweep. Widths cover every architectural scalar
	 * plus the odd sizes MMIOBusClassifySpan accepts (1..32). */
	long compared = 0, mismatches = 0, resolved = 0, mixed = 0, absent = 0;
	for (int p = 0; p < n_probes; p++) {
		for (unsigned sz = 1; sz <= 32; sz++) {
			const uint32_t a = probes[p];
			if ((uint64_t)a + sz > 0x100000000ull) continue;
			const int f = mmio_span_uniform_owner_fast_for_test(a, sz);
			const int l = mmio_span_uniform_owner_legacy_for_test(a, sz);
			const int o = oracle_owner_span(a, sz);
			compared++;
			if (f != l || f != o) {
				mismatches++;
				if (mismatches <= 10)
					fprintf(stderr, "MISMATCH addr=0x%08x sz=%u fast=%d legacy=%d oracle=%d\n",
					        a, sz, f, l, o);
			}
			if (f >= 0) resolved++; else if (f == -1) absent++; else mixed++;
		}
	}
	CHECK("fast == legacy == oracle on every probed span", mismatches == 0);
	/* Coverage control: the sweep must actually have produced all three
	 * verdicts, or "0 mismatches" would be vacuous. */
	CHECK("sweep produced RESOLVED spans", resolved > 100);
	CHECK("sweep produced MIXED spans", mixed > 100);
	CHECK("sweep produced ABSENT spans", absent > 10);
	printf("[span-scan] compared=%ld resolved=%ld mixed=%ld absent=%ld mismatches=%ld\n",
	       compared, resolved, mixed, absent, mismatches);

	/* The public classifier must agree with the oracle in whichever mode this
	 * process is running -- this is what exercises the env gate. */
	long cls_bad = 0, inter_bad = 0;
	for (int p = 0; p < n_probes; p++) {
		for (unsigned sz = 1; sz <= 8; sz++) {
			const uint32_t a = probes[p];
			if ((uint64_t)a + sz > 0x100000000ull) continue;
			MMIOResolvedSpan span;
			const MMIOBusSpanClass c = MMIOBusClassifySpan(a, sz, &span);
			const int o = oracle_owner_span(a, sz);
			const MMIOBusSpanClass want = (o == -2) ? MMIO_SPAN_INVALID
			                            : (o == -1) ? MMIO_SPAN_ABSENT
			                                        : MMIO_SPAN_RESOLVED;
			if (c != want) cls_bad++;
			if (c == MMIO_SPAN_RESOLVED) {
				if (span.region_index() != o) cls_bad++;
				/* Token currency is defined only for architectural scalar
				 * widths; ClassifySpan itself accepts 1..32. */
				if ((sz == 1 || sz == 2 || sz == 4 || sz == 8) &&
				    !MMIOBusResolvedSpanCurrent(&span)) cls_bad++;
			}
			if (MMIOBusSpanIntersects(a, sz) != oracle_intersects(a, sz)) inter_bad++;
		}
	}
	CHECK("MMIOBusClassifySpan matches the oracle", cls_bad == 0);
	CHECK("MMIOBusSpanIntersects matches the oracle", inter_bad == 0);

	/* A token must stop being current when a byte of its span is not its own. */
	MMIOResolvedSpan dup;
	CHECK("resolve inside the duplicate pair",
	      MMIOBusClassifySpan(0x1000203E, 2, &dup) == MMIO_SPAN_RESOLVED);
	CHECK("that span belongs to the duplicate pair's winner", dup.region_index() == 4);
	MMIOResolvedSpan straddle;
	CHECK("a span straddling the tiny nested region is INVALID",
	      MMIOBusClassifySpan(0x1000203E, 4, &straddle) == MMIO_SPAN_INVALID);

	/* Timing A/B. Same call sequence, the two implementations, one process --
	 * so a foreign load on the machine perturbs both arms together and the
	 * RATIO survives. Reported, never asserted. */
	{
		static const struct { uint32_t a; unsigned sz; } mix[] = {
			{ 0x10001820, 4 }, { 0x10002040, 2 }, { 0x1000F000, 4 },
			{ 0x20000000, 4 }, { 0x30000100, 1 }, { 0x40000000, 4 },
			{ 0x10001FFE, 4 }, { 0x30001800, 8 },
		};
		const int nmix = (int)(sizeof(mix) / sizeof(mix[0]));
		const long iters = 400000;
		volatile long sink = 0;
		struct timespec t0, t1;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		for (long i = 0; i < iters; i++)
			for (int j = 0; j < nmix; j++)
				sink += mmio_span_uniform_owner_legacy_for_test(mix[j].a, mix[j].sz);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		const double ns_legacy = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec))
		                         / (double)(iters * nmix);
		clock_gettime(CLOCK_MONOTONIC, &t0);
		for (long i = 0; i < iters; i++)
			for (int j = 0; j < nmix; j++)
				sink += mmio_span_uniform_owner_fast_for_test(mix[j].a, mix[j].sz);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		const double ns_fast = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec))
		                       / (double)(iters * nmix);
		printf("[span-scan] per-query legacy=%.1fns fast=%.1fns speedup=%.2fx "
		       "(regions=%d, sink=%ld)\n",
		       ns_legacy, ns_fast, ns_legacy / ns_fast, n_layout, (long)sink);
	}

	printf("test_mmio_span_scan: %d checks passed, %d failed (mode=%s)\n",
	       n_pass, n_fail, fast_env ? "NS_MMIO_SPAN_FAST=1" : "legacy per-byte");
	return n_fail ? 1 : 0;
}
