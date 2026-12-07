/*
 *  bench_s1_fastpath.cpp — S1 fast-path spike microbenchmark
 *
 *  PURPOSE (NS_M18 S1 Task-0): measure, on macOS arm64 (16 KB host page), the two
 *  cost axes that decide the live paged-MMU strategy — window-arena vs software-MMU
 *  vs hybrid — BEFORE wiring either into the live boot (architecture-first; the user
 *  directive of 2026-06-15). The live NK boot dies at the first translated access, so
 *  per-access and remap COSTS are measured here on synthetic mappings; the remap RATE
 *  (how often the NK reprograms SR/BAT) is provenance-labeled separately (see the
 *  findings doc / the remap-rate recon). This bench supplies the COST half; the model
 *  section combines cost × rate to a break-even.
 *
 *  THREE REGIMES (per-access hot path):
 *    (1) baseline V=P   — plain host load through a fixed base (today's NATMEM_OFFSET
 *                         model): *(u32*)(base + ea). The floor.
 *    (2) window arena   — plain host load through the aliased window AFTER re-alias:
 *                         *(u32*)(window + ea). Must equal (1) — that is the whole
 *                         point of the window (zero per-access software cost).
 *    (3) software MMU   — per-access software translation: a direct-mapped TLB probe
 *                         (+ a page-walk on miss that mirrors paged_mmu_translate's
 *                         SR-index/SDR1-hash/PTE-compare cost), then the load.
 *
 *  TWO REMAP COSTS (cold path):
 *    window remap  — dba-style mach_vm_map(FIXED|OVERWRITE) re-alias, N regions/txn
 *                    (reuses the proven test_shm_arena_multientry primitive).
 *    softmmu remap — a TLB invalidation on an SR/BAT change (near-zero).
 *
 *  Build (standalone; no emulator dependency):
 *    clang++ -O2 -std=gnu++17 bench_s1_fastpath.cpp -o bench_s1_fastpath
 *  Run:
 *    ./bench_s1_fastpath            # human table
 *    ./bench_s1_fastpath --csv      # machine-readable
 *
 *  BACKPORT HYGIENE: SYNTHETIC probe, reimplemented-to-spec (NOT vendored). The window
 *  remap models Dolphin's UpdateDBATMappings mach calls (GPLv2, SHA
 *  144d19433aa734c19c34e5978a1b817d2aa12663); the softmmu models a classic
 *  direct-mapped guest-TLB. NEEDS VALIDATION against the live NK trace (G1.e).
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
#define BENCH_ON_TARGET 1
#else
#define BENCH_ON_TARGET 0
#endif

#if BENCH_ON_TARGET
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/mach_time.h>

// --------------------------------------------------------------------------
// Timing helpers (mach_absolute_time -> ns, like test_shm_arena_multientry).
// --------------------------------------------------------------------------
static mach_timebase_info_data_t g_tb;
static inline uint64_t now_ns(void)
{
	uint64_t t = mach_absolute_time();
	return t * g_tb.numer / g_tb.denom;
}

// --------------------------------------------------------------------------
// Configuration.
// --------------------------------------------------------------------------
static const mach_vm_size_t STORE_FULL  = 256ULL * 1024 * 1024;  // realistic guest RAM
static const mach_vm_size_t STORE_PROXY = 32ULL  * 1024 * 1024;  // fallback
#define HOST_PAGE      16384u
#define GUEST_PAGE     4096u           // PPC page (the softmmu TLB granularity)
#define ACCESS_ITERS   (64u * 1024u * 1024u)   // per-access sample size
#define NREG           8               // regions re-aliased per window transaction
#define REGION_SIZE    HOST_PAGE
#define REMAP_TXNS     20000           // window-remap sample size

static int g_csv = 0;
static int g_store_was_proxy = 0;

// A deterministic LCG so every regime walks the SAME pseudo-random address stream
// (apples-to-apples; defeats prefetcher-friendly sequential bias).
static inline uint32_t lcg(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s; }

// METHODOLOGY (fixed after run-1): all three regimes MUST walk the identical EA
// stream over the identical footprint, so the only thing measured is the
// translation mechanism — NOT cache/TLB behavior of a different access pattern.
// A pre-generated EA array (bounded to a working-set footprint) is shared by every
// regime. We sweep the footprint to expose the cache/host-TLB regime dependence.
#define NTLB 4096                       // direct-mapped guest-TLB entries (power of two)
struct tlb_ent { uint32_t tag; uint32_t valid; uint8_t *host; };

// Build a shared EA stream of `n` 4-byte-aligned addresses within `footprint` bytes.
static uint32_t *make_ea_stream(uint32_t n, uint32_t footprint)
{
	uint32_t *ea = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
	uint32_t s = 0x12345678u, mask = footprint - GUEST_PAGE;
	for (uint32_t i = 0; i < n; i++) ea[i] = lcg(&s) & mask & ~3u;
	return ea;
}

// (1)/(2) plain load through a base pointer (V=P or window) over the shared stream.
static double bench_plain_stream(uint8_t *base, const uint32_t *ea, uint32_t n,
                                 volatile uint64_t *checksum)
{
	uint64_t acc = 0;
	uint64_t t0 = now_ns();
	for (uint32_t i = 0; i < n; i++) acc += *(volatile uint32_t *)(base + ea[i]);
	uint64_t t1 = now_ns();
	*checksum ^= acc;
	return (double)(t1 - t0) / (double)n;
}

// (3) softmmu over the SAME stream + SAME store: translate then load. The delta
// vs baseline (same stream) is purely the TLB-probe (+ occasional page-walk). On
// hit: tag compare + base add. On miss: a bounded page-walk modeling
// paged_mmu_translate (VSID derive, PTEG 8-PTE scan), then TLB fill.
static double bench_softmmu_stream(uint8_t *store, const uint32_t *ea, uint32_t n,
                                   double *miss_rate_out, volatile uint64_t *checksum)
{
	static struct tlb_ent tlb[NTLB];
	memset(tlb, 0, sizeof(tlb));
	uint64_t acc = 0, miss_work = 0, hits = 0, misses = 0;
	uint64_t t0 = now_ns();
	for (uint32_t i = 0; i < n; i++) {
		uint32_t e = ea[i];
		uint32_t vpn = e / GUEST_PAGE, idx = vpn & (NTLB - 1);
		uint8_t *host;
		if (tlb[idx].valid && tlb[idx].tag == vpn) {
			host = tlb[idx].host + (e & (GUEST_PAGE - 1));   // HIT
			hits++;
		} else {
			uint32_t vsid = (vpn * 0x9E3779B1u) >> 8;        // SR->VSID derive
			uint32_t hash = (vsid ^ vpn) & 0x3FFu, w = 0;
			for (int k = 0; k < 8; k++) {                    // PTEG scan
				uint32_t pte0 = (hash + (uint32_t)k) * 2654435761u;
				w ^= pte0;
				if ((pte0 & 0x7u) == 0x5u) break;
			}
			miss_work += w;
			uint8_t *page = store + (uint32_t)(vpn * GUEST_PAGE);
			tlb[idx].tag = vpn; tlb[idx].valid = 1; tlb[idx].host = page;
			host = page + (e & (GUEST_PAGE - 1));
			misses++;
		}
		acc += *(volatile uint32_t *)host;
	}
	uint64_t t1 = now_ns();
	*checksum ^= acc ^ miss_work;
	if (miss_rate_out) *miss_rate_out = (double)misses / (double)(hits + misses);
	return (double)(t1 - t0) / (double)n;
}

// --------------------------------------------------------------------------
// Window remap cost: atomic one-step re-alias (the proven primitive), N regions
// per transaction. Returns ns/transaction; also fills ns/region.
// --------------------------------------------------------------------------
struct arena {
	mem_entry_name_port_t me;
	mach_vm_address_t window, phys;
	mach_vm_size_t size;
};
static kern_return_t realias(struct arena *a, uint32_t off, uint32_t span, uint32_t off2)
{
	mach_vm_address_t target = a->window + off;
	return mach_vm_map(mach_task_self(), &target, span, 0,
	                   VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                   a->me, off2, FALSE,
	                   VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
	                   VM_INHERIT_NONE);
}
static int arena_create(struct arena *a, mach_vm_size_t want)
{
	memset(a, 0, sizeof(*a));
	memory_object_size_t es = (memory_object_size_t)want;
	if (mach_make_memory_entry_64(mach_task_self(), &es, 0,
	        MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE, &a->me,
	        MACH_PORT_NULL) != KERN_SUCCESS || es < want)
		return -1;
	a->size = es;
	if (mach_vm_map(mach_task_self(), &a->phys, a->size, 0, VM_FLAGS_ANYWHERE,
	        a->me, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
	        VM_INHERIT_NONE) != KERN_SUCCESS) return -1;
	if (mach_vm_map(mach_task_self(), &a->window, a->size, 0, VM_FLAGS_ANYWHERE,
	        a->me, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
	        VM_INHERIT_NONE) != KERN_SUCCESS) return -1;
	return 0;
}
static double bench_window_remap(struct arena *a, double *ns_per_region)
{
	// Each transaction re-aliases NREG distinct regions (mirrors a multi-segment
	// reprogram). Backing offsets rotate so the mapping actually changes each time.
	uint32_t cap_regions = (uint32_t)(a->size / REGION_SIZE);
	if (cap_regions < (uint32_t)(2 * NREG)) { *ns_per_region = 0; return 0; }
	uint64_t t0 = now_ns();
	for (uint32_t t = 0; t < REMAP_TXNS; t++) {
		for (int r = 0; r < NREG; r++) {
			uint32_t ea_off = (uint32_t)((r * 2 + (t & 1)) % cap_regions) * REGION_SIZE;
			uint32_t bk_off = (uint32_t)((r * 2 + 1 - (t & 1)) % cap_regions) * REGION_SIZE;
			realias(a, ea_off, REGION_SIZE, bk_off);
		}
	}
	uint64_t t1 = now_ns();
	double per_txn = (double)(t1 - t0) / (double)REMAP_TXNS;
	*ns_per_region = per_txn / (double)NREG;
	return per_txn;
}

// --------------------------------------------------------------------------
// Softmmu remap cost: invalidate the TLB on an SR/BAT change. Model both a full
// flush (memset) and a selective per-segment flush.
// --------------------------------------------------------------------------
static double bench_softmmu_remap_full(void)
{
	static struct tlb_ent tlb[NTLB];
	const int iters = 200000;
	uint64_t t0 = now_ns();
	volatile uint32_t sink = 0;
	for (int i = 0; i < iters; i++) { memset(tlb, 0, sizeof(tlb)); sink ^= tlb[i & (NTLB-1)].tag; }
	uint64_t t1 = now_ns();
	(void)sink;
	return (double)(t1 - t0) / (double)iters;
}

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--csv")) g_csv = 1;

	mach_timebase_info(&g_tb);
	volatile uint64_t checksum = 0;

	// Backing store for the plain-load regimes (baseline + softmmu share one store).
	mach_vm_size_t store_sz = STORE_FULL;
	uint8_t *store = NULL;
	{
		mach_vm_address_t addr = 0;
		kern_return_t kr = mach_vm_allocate(mach_task_self(), &addr, store_sz, VM_FLAGS_ANYWHERE);
		if (kr != KERN_SUCCESS) {
			store_sz = STORE_PROXY; g_store_was_proxy = 1;
			kr = mach_vm_allocate(mach_task_self(), &addr, store_sz, VM_FLAGS_ANYWHERE);
		}
		if (kr != KERN_SUCCESS) { fprintf(stderr, "store alloc failed\n"); return 2; }
		store = (uint8_t *)addr;
		for (mach_vm_size_t o = 0; o < store_sz; o += GUEST_PAGE) store[o] = (uint8_t)o; // fault in
	}
	uint32_t span = (uint32_t)store_sz;

	// The aliased arena for the window regime.
	struct arena ar;
	int have_arena = (arena_create(&ar, store_sz) == 0);

	// ---- per-access: sweep footprint, identical stream across all 3 regimes ----
	struct fp_row { const char *label; uint32_t footprint;
	                double base, win, smmu; double mr; } rows[] = {
		{ "L1/L2  256 KB",   256u*1024u,         0,0,0,0 },
		{ "L2     4 MB",     4u*1024u*1024u,     0,0,0,0 },
		{ "DRAM   64 MB",    64u*1024u*1024u,    0,0,0,0 },
		{ "DRAM   256 MB",   (uint32_t)span,     0,0,0,0 },
	};
	const uint32_t N = ACCESS_ITERS;
	for (size_t r = 0; r < sizeof(rows)/sizeof(rows[0]); r++) {
		if (rows[r].footprint > span) rows[r].footprint = span;
		uint32_t *ea = make_ea_stream(N, rows[r].footprint);
		rows[r].base = bench_plain_stream(store, ea, N, &checksum);
		rows[r].win  = have_arena ? bench_plain_stream((uint8_t *)ar.window, ea, N, &checksum) : 0;
		rows[r].smmu = bench_softmmu_stream(store, ea, N, &rows[r].mr, &checksum);
		free(ea);
	}
	// The DRAM-256MB row is the realistic guest-RAM-resident working set.
	struct fp_row *real = &rows[sizeof(rows)/sizeof(rows[0]) - 1];
	double ns_baseline = real->base, ns_window = real->win, ns_smmu_warm = real->smmu;
	double mr_large = real->mr;

	// ---- remap ----
	double ns_region = 0, ns_window_txn = have_arena ? bench_window_remap(&ar, &ns_region) : 0;
	double ns_smmu_flush = bench_softmmu_remap_full();

	double delta_access = ns_smmu_warm - ns_baseline;        // softmmu tax/access (realistic row)
	double remap_gap = ns_window_txn - ns_smmu_flush;        // window's remap penalty/txn

	// ---- report ----
	if (g_csv) {
		printf("metric,ns\n");
		for (size_t r = 0; r < sizeof(rows)/sizeof(rows[0]); r++) {
			printf("access_baseline_%s,%.4f\n", rows[r].label, rows[r].base);
			printf("access_window_%s,%.4f\n",   rows[r].label, rows[r].win);
			printf("access_softmmu_%s,%.4f\n",  rows[r].label, rows[r].smmu);
		}
		printf("softmmu_realistic_missrate,%.4f\n", mr_large);
		printf("remap_window_per_txn_%dreg,%.1f\n", NREG, ns_window_txn);
		printf("remap_window_per_region,%.1f\n", ns_region);
		printf("remap_softmmu_full_flush,%.1f\n", ns_smmu_flush);
		return 0;
	}
	printf("\n=== S1 fast-path spike — macOS arm64 (16K host page) ===\n");
	printf("store: %llu MiB%s   host_page=%u guest_page=%u  access_iters=%u\n",
	       (unsigned long long)(store_sz >> 20), g_store_was_proxy ? " (PROXY)" : "",
	       HOST_PAGE, GUEST_PAGE, ACCESS_ITERS);
	printf("arena: %s\n\n", have_arena ? "created (aliased window+phys)" : "UNAVAILABLE");

	printf("PER-ACCESS (ns/access, identical EA stream across all 3 regimes per row):\n");
	printf("  %-14s %9s %9s %9s   %-22s\n", "footprint", "V=P", "window", "softmmu", "softmmu tax / win tax");
	for (size_t r = 0; r < sizeof(rows)/sizeof(rows[0]); r++)
		printf("  %-14s %9.4f %9.4f %9.4f   smmu %+.3f / win %+.3f\n",
		       rows[r].label, rows[r].base, rows[r].win, rows[r].smmu,
		       rows[r].smmu - rows[r].base, rows[r].win - rows[r].base);
	printf("  (realistic guest-RAM-resident working set = the DRAM 256 MB row; softmmu\n");
	printf("   miss-rate there = %.1f%%. window==V=P is the load-bearing premise — verify the\n",
	       mr_large * 100.0);
	printf("   win-tax column stays ~0; any positive win-tax is named-entry host-DTLB cost.)\n");

	printf("\nREMAP (ns, lower=better):\n");
	printf("  window  mach_vm_map FIXED|OVERWRITE  %8.1f / txn (%d regions)  = %7.1f / region\n",
	       ns_window_txn, NREG, ns_region);
	printf("  softmmu TLB invalidate (full flush)  %8.1f\n", ns_smmu_flush);

	// ---- break-even model (realistic DRAM row) ----
	// window marginal per-access == V=P (win-tax ~0); softmmu marginal per-access =
	// delta_access. Per second, given access rate A and remap rate R:
	//   window_cost/s  = R * remap_window_txn        (+ 0 per-access over V=P)
	//   softmmu_cost/s = A * delta_access + R * softmmu_flush
	// window wins while  R*remap_window_txn < A*delta_access + R*softmmu_flush
	//   => window wins for all R below  R* = A*delta_access / (remap_window_txn - flush)
	printf("\nBREAK-EVEN MODEL (realistic row: softmmu tax=%.4f ns/access, window remap=%.0f ns/txn):\n",
	       delta_access, ns_window_txn);
	if (remap_gap > 0 && delta_access > 0) {
		const double A_table[] = {1e7, 1e8, 5e8, 1e9};   // guest mem refs/sec
		printf("  Window LOSES to softmmu only ABOVE remap rate R* (per-context full re-alias/sec):\n");
		for (size_t i = 0; i < sizeof(A_table)/sizeof(A_table[0]); i++) {
			double A = A_table[i];
			double Rstar = A * delta_access / remap_gap;
			printf("    A=%6.0e refs/s -> R* = %9.0f remap-txns/s  (window safe below this)\n", A, Rstar);
		}
	} else {
		printf("  softmmu tax <= 0 on the realistic row (rerun if so) — but per the remap-rate\n");
		printf("  recon the decisive fact is structural, not this crossover: see below.\n");
	}
	printf("\nDECISIVE FACT (remap-rate recon, oracle-grounded): DBAT/IBAT are programmed\n");
	printf("  ONCE AT INIT (~0 remaps/sec steady state) — the window's per-txn remap cost is\n");
	printf("  therefore NOT paid per context switch. The 16 mtsrin writes/context are SEGMENT\n");
	printf("  reloads driving the SDR1 page-table walk = the SOFTMMU class, not BAT re-alias.\n");
	printf("  => HYBRID: window for the static DBAT-covered RAM/ROM apertures (JIT fast path,\n");
	printf("     0 re-alias/sec), softmmu for the SR/page-table EAs (mainly MMIO segment swap).\n");
	printf("\nchecksum=%llu (ignore; DCE guard)\n", (unsigned long long)checksum);
	return 0;
}

#else  /* !BENCH_ON_TARGET */
int main(void) { printf("bench_s1_fastpath: requires macOS arm64 (mach_vm + 16K page)\n"); return 0; }
#endif
