/*
 *  test_mmio_span_hull.cpp - differential + census test for the MMIO span
 *  HULL EARLY-OUT (#1151 BA).
 *
 *  The early-out claims: a span disjoint from the union bounding box of every
 *  registered region touches no region, so it can be answered without a scan.
 *  This test refuses to take that on trust. It proves, exhaustively and against
 *  an INDEPENDENTLY WRITTEN per-byte oracle, that arming the hull changes no
 *  answer anywhere -- in BOTH implementations (fast and legacy per-byte) and on
 *  BOTH a tight device cluster (where the early-out fires constantly) and an
 *  edge layout with regions at address 0 and at the 2^32 edge (where the hull
 *  spans the whole address space and the early-out can never fire).
 *
 *  Run:  ./test_mmio_span_hull cluster
 *        ./test_mmio_span_hull edge
 *  each also with NS_MMIO_SPAN_FAST=1 so the gated public helpers are covered
 *  in both of their modes.
 */
#include "mmio_bus.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

static int n_pass = 0, n_fail = 0;
#define CHECK(msg, cond) do { \
	if (cond) n_pass++; \
	else { n_fail++; fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); } \
} while (0)

static uint64_t dev_read(void *, uint32_t, unsigned) { return 0; }
static void dev_write(void *, uint32_t, unsigned, uint64_t) {}
static const MMIODevice dev = { "hull-test", 0, dev_read, dev_write, 0 };

struct Layout { uint32_t base, size; MMIORegionKind kind; };
#define D MMIO_TRAPPED
/* One region is registered SPARSE. Sparse regions are deliberately EXCLUDED
 * from the mmio_bus_lo/hi trap hull, so a hull built from that pair instead of
 * from the regions themselves would make this region invisible to the
 * early-out. It is placed at the top of the address range precisely so that
 * mistake changes an answer. */
#define S MMIO_TRAPPED_SPARSE

/* CLUSTER: shaped like the real machine -- every device inside one high band,
 * with the guest's RAM and ROM physical addresses far below it. Nested,
 * duplicate (index tie-break), adjacent, and a hole INSIDE the hull so the
 * early-out cannot be right merely by being lucky. */
static const Layout layout_cluster[] = {
	{ 0xF3000000, 0x100000, D },  // 0 container (VIA/SCC-ish band)
	{ 0xF3001000, 0x01000, D },   // 1 nested
	{ 0xF3001800, 0x00100, D },   // 2 nested deeper
	{ 0xF3001900, 0x00100, D },   // 3 adjacent sibling of 2
	{ 0xF3002000, 0x01000, D },   // 4 nested, same size as 1
	{ 0xF3002000, 0x01000, D },   // 5 EXACT duplicate of 4 -> tie by index
	{ 0xF3002040, 0x00004, D },   // 6 tiny, inside the duplicate pair
	{ 0xF30FFFFC, 0x00004, D },   // 7 flush against the container's top edge
	{ 0xF8000000, 0x00004, D },   // 8 isolated tiny, far above the container
	{ 0xF8000004, 0x00004, D },   // 9 adjacent to 8, different owner
	{ 0xF2000000, 0x00100, D },   // 10 below the container -> sets hull_lo
	{ 0xFE000000, 0x00100, S },   // 11 SPARSE, above everything -> sets hull_hi
	{ 0xF5000000, 0x02000, D },   // 12 container in the hull's interior hole
	{ 0xF5000100, 0x00001, D },   // 13 single byte nested
	{ 0xF5000101, 0x00001, D },   // 14 single byte, adjacent
	{ 0xF5001000, 0x00800, D },   // 15 nested, ends mid-container
};
/* One aperture, shaped like the real framebuffer aperture (main_unix.cpp is
 * the only MMIO_APERTURE registration in the tree). It sits far from every
 * trapped region so the aperture hull is independent of the region hull. */
static const Layout aperture_cluster = { 0x81000000, 0x00800000, MMIO_APERTURE };

/* EDGE: a region at address 0 and one flush against 2^32, so the hull is the
 * ENTIRE address space and the early-out must never fire. This is the case in
 * which a buggy early-out would be invisible on the cluster layout. */
static const Layout layout_edge[] = {
	{ 0x00000000, 0x00100, D },   // 0 at address zero -> hull_lo = 0
	{ 0xFFFFFF00, 0x00100, S },   // 1 SPARSE, flush at 2^32 -> hull_hi = 2^32
	{ 0x10000000, 0x10000, D },   // 2 container
	{ 0x10001000, 0x01000, D },   // 3 nested
	{ 0x10001800, 0x00100, D },   // 4 nested deeper
	{ 0x10001900, 0x00100, D },   // 5 adjacent sibling
	{ 0x10002000, 0x01000, D },   // 6 nested
	{ 0x10002000, 0x01000, D },   // 7 EXACT duplicate of 6
	{ 0x10002040, 0x00004, D },   // 8 tiny inside the pair
	{ 0x1000FFFC, 0x00004, D },   // 9 flush at the container top
	{ 0x20000000, 0x00004, D },   // 10
	{ 0x20000004, 0x00004, D },   // 11
	{ 0x30000000, 0x02000, D },   // 12
	{ 0x30000100, 0x00001, D },   // 13
	{ 0x30000101, 0x00001, D },   // 14
	{ 0x30001000, 0x00800, D },   // 15
};
/* Edge layout: the aperture also sits at the very top so the aperture hull
 * likewise covers a maximal range. */
static const Layout aperture_edge = { 0xF0000000, 0x00800000, MMIO_APERTURE };

static const Layout *layout = 0;
static int n_layout = 0;

/* Independent per-byte oracle written from the SPEC (smallest containing region
 * wins, ties to the lowest registration index) -- not derived from either
 * implementation, and with no notion of a hull at all. */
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

static uint32_t probes[16 * 16 * 4];
static int n_probes = 0;
static void add_probe(uint64_t a)
{
	if (a > 0xFFFFFFFFull) return;
	for (int i = 0; i < n_probes; i++) if (probes[i] == (uint32_t)a) return;
	probes[n_probes++] = (uint32_t)a;
}

enum { C_OWNER_CALLS = 0, C_OWNER_ABSENT, C_OWNER_MIXED, C_OWNER_RESOLVED,
       C_OWNER_HULL_OUT, C_INTER_CALLS, C_INTER_TRUE, C_INTER_HULL_OUT,
       C_AP_CALLS, C_AP_TRUE, C_AP_HULL_OUT, C_CLASSIFY, C_CURRENT, C_RESOLVE,
       C_N };

int main(int argc, char **argv)
{
	/* Bare invocation (the CI gate runs binaries with no arguments) must cover
	 * BOTH layouts. The registry cannot be emptied once populated, so run each
	 * layout in its own process rather than silently testing only one. */
	if (argc == 1) {
		static const char *const modes[2] = { "cluster", "edge" };
		int rc = 0;
		for (int i = 0; i < 2; i++) {
			const pid_t pid = fork();
			if (pid < 0) { fprintf(stderr, "FAIL: fork\n"); return 1; }
			if (pid == 0) {
				char *av[3] = { argv[0], (char *)modes[i], 0 };
				execv(argv[0], av);
				_exit(127);
			}
			int st = 0;
			if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
				rc = 1;
		}
		return rc;
	}

	const bool edge = (argc > 1 && strcmp(argv[1], "edge") == 0);
	layout   = edge ? layout_edge : layout_cluster;
	n_layout = 16;
	const Layout ap = edge ? aperture_edge : aperture_cluster;

	/* EMPTY REGISTRY. hull_lo == hull_hi == 0; with the early-out armed every
	 * span must still be reported absent, which is also the truth. Done before
	 * any registration because the registry cannot be emptied again. */
	mmio_span_hull_set_for_test(1);
	CHECK("empty registry: no span intersects (hull armed)",
	      !MMIOBusSpanIntersects(0x00000000, 4) &&
	      !MMIOBusSpanIntersects(0xF3000000, 4) &&
	      !MMIOBusSpanIntersects(0xFFFFFFFC, 4));
	CHECK("empty registry: no aperture in range (hull armed)",
	      !MMIOApertureSpanInRange(0xF3000000, 4));
	mmio_span_hull_set_for_test(0);

	for (int i = 0; i < n_layout; i++)
		CHECK("register", MMIOBusRegister(layout[i].base, layout[i].size,
		                                  layout[i].kind, &dev));
	CHECK("register aperture", MMIOBusRegister(ap.base, ap.size, ap.kind, &dev));
	MMIOBusActivate();
	CHECK("bus active", mmio_bus_active);

	/* Positive controls: the registry is really populated and really does
	 * prefer the more specific owner, so "the two agree" below cannot be two
	 * agreeing empty scans. */
	if (!edge) {
		CHECK("control: container owns a plain byte", MMIOBusLookup(0xF30F0000) == 0);
		CHECK("control: nested beats container",      MMIOBusLookup(0xF3001820) == 2);
		CHECK("control: duplicate tie -> lowest index", MMIOBusLookup(0xF3002100) == 4);
		CHECK("control: hull-interior hole is unowned", MMIOBusLookup(0xF4000000) < 0);
		CHECK("control: below the hull is unowned",     MMIOBusLookup(0x00010000) < 0);
	} else {
		CHECK("control: region at address 0 owns byte 0", MMIOBusLookup(0) == 0);
		CHECK("control: region at the 2^32 edge owns its top byte",
		      MMIOBusLookup(0xFFFFFFFF) == 1);
		CHECK("control: nested beats container", MMIOBusLookup(0x10001820) == 4);
	}

	for (int i = 0; i < n_layout; i++)
		for (int d = -4; d <= 4; d++) {
			add_probe((int64_t)layout[i].base + d);
			add_probe((int64_t)layout[i].base + layout[i].size + d);
		}
	/* Addresses the real guest actually issues: RAM/ROM physical, plus the
	 * hull's interior hole and both hull edges. */
	add_probe(0x00000000); add_probe(0x00001000); add_probe(0x0003F91C);
	add_probe(0x10000000); add_probe(0x40000000); add_probe(0x68000000);
	add_probe(0xF4000000); add_probe(0xFFFFFFF0);
	for (int d = -4; d <= 4; d++) {
		add_probe((int64_t)ap.base + d);
		add_probe((int64_t)ap.base + ap.size + d);
	}

	/* ------------------------------------------------------------------
	 * The core claim: arming the hull changes NO answer, for either
	 * implementation, on any span -- and both agree with the oracle.
	 * ------------------------------------------------------------------ */
	long compared = 0, mismatch = 0, resolved = 0, mixed = 0, absent = 0;
	long inter_bad = 0, inter_true = 0, inter_false = 0;
	for (int p = 0; p < n_probes; p++) {
		for (unsigned sz = 1; sz <= 32; sz++) {
			const uint32_t a = probes[p];
			if ((uint64_t)a + sz > 0x100000000ull) continue;
			const int o = oracle_owner_span(a, sz);
			int v[4];
			mmio_span_hull_set_for_test(0);
			v[0] = mmio_span_uniform_owner_fast_for_test(a, sz);
			v[1] = mmio_span_uniform_owner_legacy_for_test(a, sz);
			const bool i0 = MMIOBusSpanIntersects(a, sz);
			mmio_span_hull_set_for_test(1);
			v[2] = mmio_span_uniform_owner_fast_for_test(a, sz);
			v[3] = mmio_span_uniform_owner_legacy_for_test(a, sz);
			const bool i1 = MMIOBusSpanIntersects(a, sz);
			// #3242: fast-clear must never fire when a region or aperture owns/intersects the span.
			if (MMIOBusSpanFastClear(a, sz) && (o != -1 || MMIOApertureSpanInRange(a, sz)))
				mismatch++;
			mmio_span_hull_set_for_test(0);
			if (MMIOBusSpanFastClear(a, sz)) mismatch++;
			compared++;
			if (v[0] != o || v[1] != o || v[2] != o || v[3] != o) {
				mismatch++;
				if (mismatch <= 10)
					fprintf(stderr, "MISMATCH addr=0x%08x sz=%u fast=%d legacy=%d "
					        "fast+hull=%d legacy+hull=%d oracle=%d\n",
					        a, sz, v[0], v[1], v[2], v[3], o);
			}
			const bool truth = oracle_intersects(a, sz);
			if (i0 != truth || i1 != truth) inter_bad++;
			if (truth) inter_true++; else inter_false++;
			if (o >= 0) resolved++; else if (o == -1) absent++; else mixed++;
		}
	}
	CHECK("hull ON == hull OFF == oracle on every probed span", mismatch == 0);
	CHECK("MMIOBusSpanIntersects unchanged by the hull", inter_bad == 0);
	/* Coverage controls: none of the zeros above may be vacuous. */
	CHECK("sweep produced RESOLVED spans", resolved > 100);
	CHECK("sweep produced MIXED spans",    mixed > 100);
	CHECK("sweep produced ABSENT spans",   absent > 100);
	CHECK("sweep produced intersecting spans",     inter_true > 100);
	CHECK("sweep produced non-intersecting spans", inter_false > 100);
	/* Aperture predicate: same treatment, its own hull, its own oracle. */
	{
		long ap_bad = 0, ap_true = 0, ap_false = 0;
		for (int p = 0; p < n_probes; p++)
			for (unsigned sz = 1; sz <= 32; sz++) {
				const uint32_t a = probes[p];
				if ((uint64_t)a + sz > 0x100000000ull) continue;
				bool truth = false;
				for (unsigned i = 0; i < sz && !truth; i++)
					if ((uint64_t)(a + i) - ap.base < ap.size) truth = true;
				mmio_span_hull_set_for_test(0);
				const bool r0 = MMIOApertureSpanInRange(a, sz);
				mmio_span_hull_set_for_test(1);
				const bool r1 = MMIOApertureSpanInRange(a, sz);
				mmio_span_hull_set_for_test(0);
				if (r0 != truth || r1 != truth) ap_bad++;
				if (truth) ap_true++; else ap_false++;
			}
		CHECK("MMIOApertureSpanInRange unchanged by the hull", ap_bad == 0);
		CHECK("aperture sweep produced in-range spans", ap_true > 10);
		CHECK("aperture sweep produced out-of-range spans", ap_false > 100);
	}
	printf("[span-hull] layout=%s compared=%ld resolved=%ld mixed=%ld absent=%ld "
	       "mismatches=%ld inter_bad=%ld\n",
	       edge ? "edge" : "cluster", compared, resolved, mixed, absent,
	       mismatch, inter_bad);

	/* ------------------------------------------------------------------
	 * The census must observe the early-out actually firing -- or not.
	 * ------------------------------------------------------------------ */
	{
		uint64_t c[C_N];
		memset(c, 0, sizeof(c));
		/* Independent hull oracle: the union bounding box recomputed from the
		 * layout table, with no reference to the implementation's own hull. */
		uint64_t t_lo = layout[0].base, t_hi = (uint64_t)layout[0].base + layout[0].size;
		for (int i = 1; i < n_layout; i++) {
			if (layout[i].base < t_lo) t_lo = layout[i].base;
			if ((uint64_t)layout[i].base + layout[i].size > t_hi)
				t_hi = (uint64_t)layout[i].base + layout[i].size;
		}
		long want_hull_out = 0;
		mmio_span_census_set_for_test(1);
		mmio_span_hull_set_for_test(0);
		for (int p = 0; p < n_probes; p++)
			for (unsigned sz = 1; sz <= 8; sz++) {
				const uint32_t a = probes[p];
				if ((uint64_t)a + sz > 0x100000000ull) continue;
				MMIOResolvedSpan sp;
				(void)MMIOBusClassifySpan(a, sz, &sp);
				(void)MMIOBusSpanIntersects(a, sz);
				if ((uint64_t)a + sz <= t_lo || (uint64_t)a >= t_hi)
					want_hull_out++;
			}
		mmio_span_census_snapshot_for_test(c, C_N);
		mmio_span_census_set_for_test(0);
		mmio_span_hull_set_for_test(0);
		CHECK("census counted classify entries", c[C_CLASSIFY] > 100);
		CHECK("census counted uniform_owner calls",
		      c[C_OWNER_CALLS] >= c[C_CLASSIFY]);
		CHECK("census counted intersects calls", c[C_INTER_CALLS] > 100);
		CHECK("census verdicts sum to its calls",
		      c[C_OWNER_ABSENT] + c[C_OWNER_MIXED] + c[C_OWNER_RESOLVED] ==
		      c[C_OWNER_CALLS]);
		/* TIGHTNESS: the early-out must fire on EVERY span an independently
		 * computed bounding box proves is outside -- no more (that would be
		 * unsound) and no fewer (that would silently give back the win). This
		 * is what separates the real predicate from a narrowed one that is
		 * still correct but no longer does its job. */
		CHECK("hull early-out fires exactly when the bounding box allows",
		      (long)c[C_OWNER_HULL_OUT] == want_hull_out &&
		      (long)c[C_INTER_HULL_OUT] == want_hull_out);
		CHECK("census saw all three verdicts",
		      c[C_OWNER_ABSENT] > 0 && c[C_OWNER_MIXED] > 0 && c[C_OWNER_RESOLVED] > 0);
		if (!edge) {
			/* Cluster: RAM/ROM probes are below the hull, so the early-out has
			 * real work to skip. */
			CHECK("cluster: hull early-out is reachable", c[C_OWNER_HULL_OUT] > 0);
			CHECK("cluster: hull-out is a strict subset of absent",
			      c[C_OWNER_HULL_OUT] <= c[C_OWNER_ABSENT] &&
			      c[C_OWNER_HULL_OUT] < c[C_OWNER_CALLS]);
			CHECK("cluster: intersects hull-out reachable", c[C_INTER_HULL_OUT] > 0);
		} else {
			/* Edge: the hull is the entire address space, so the early-out is
			 * unreachable -- and must never claim otherwise. */
			CHECK("edge: hull covers everything, early-out never fires",
			      c[C_OWNER_HULL_OUT] == 0 && c[C_INTER_HULL_OUT] == 0);
		}
		printf("[span-hull] census layout=%s owner_calls=%llu absent=%llu "
		       "mixed=%llu resolved=%llu hull_out=%llu inter_calls=%llu "
		       "inter_hull_out=%llu\n", edge ? "edge" : "cluster",
		       (unsigned long long)c[C_OWNER_CALLS],
		       (unsigned long long)c[C_OWNER_ABSENT],
		       (unsigned long long)c[C_OWNER_MIXED],
		       (unsigned long long)c[C_OWNER_RESOLVED],
		       (unsigned long long)c[C_OWNER_HULL_OUT],
		       (unsigned long long)c[C_INTER_CALLS],
		       (unsigned long long)c[C_INTER_HULL_OUT]);
	}

	/* ------------------------------------------------------------------
	 * In-process timing A/B. Both arms in one process over one call
	 * sequence, so foreign host load perturbs them together and the RATIO
	 * survives. Reported, never asserted.
	 *
	 * The mix is the measured shape of the live workload (see
	 * I1151-MMIO-SPAN-FREQUENCY.md): overwhelmingly RAM physical addresses
	 * from the paged-MMU walker, with a minority of real device accesses.
	 * ------------------------------------------------------------------ */
	{
		static const struct { uint32_t a; unsigned sz; } mix_cluster[] = {
			{ 0x0003F91C, 4 }, { 0x00062000, 4 }, { 0x0010A000, 4 },
			{ 0x00400000, 4 }, { 0x68000100, 4 }, { 0x10000000, 4 },
			{ 0x005D0000, 4 }, { 0xF3001820, 4 },
		};
		static const struct { uint32_t a; unsigned sz; } mix_edge[] = {
			{ 0x10001820, 4 }, { 0x10002040, 2 }, { 0x1000F000, 4 },
			{ 0x20000000, 4 }, { 0x30000100, 1 }, { 0x40000000, 4 },
			{ 0x10001FFE, 4 }, { 0x30001800, 8 },
		};
		const int nmix = 8;
		const long iters = 400000;
		volatile long sink = 0;
		struct timespec t0, t1;
		double ns[2];
		for (int mode = 0; mode < 2; mode++) {
			mmio_span_hull_set_for_test(mode);
			clock_gettime(CLOCK_MONOTONIC, &t0);
			for (long i = 0; i < iters; i++)
				for (int j = 0; j < nmix; j++) {
					const uint32_t a = edge ? mix_edge[j].a : mix_cluster[j].a;
					const unsigned z = edge ? mix_edge[j].sz : mix_cluster[j].sz;
					sink += mmio_span_uniform_owner_fast_for_test(a, z);
				}
			clock_gettime(CLOCK_MONOTONIC, &t1);
			ns[mode] = ((t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec))
			           / (double)(iters * nmix);
		}
		mmio_span_hull_set_for_test(0);
		printf("[span-hull] per-query layout=%s fast=%.1fns fast+hull=%.1fns "
		       "speedup=%.2fx (regions=%d, sink=%ld)\n",
		       edge ? "edge" : "cluster", ns[0], ns[1], ns[0] / ns[1],
		       n_layout, (long)sink);
	}

	printf("test_mmio_span_hull: %d checks passed, %d failed (layout=%s, mode=%s)\n",
	       n_pass, n_fail, edge ? "edge" : "cluster",
	       (getenv("NS_MMIO_SPAN_FAST") && getenv("NS_MMIO_SPAN_FAST")[0] &&
	        getenv("NS_MMIO_SPAN_FAST")[0] != '0') ? "NS_MMIO_SPAN_FAST=1"
	                                              : "legacy per-byte");
	return n_fail ? 1 : 0;
}
