/*
 *  mmio_bus.cpp - Machine Layer M1 MMIO bus (see mmio_bus.h / MACHINE-LAYER-PLAN.md §2b, §2g)
 *  Locking: one per-region lock (os_unfair_lock on Apple, pthread_mutex elsewhere),
 *  held only around the device handler (never recursive, never held across sleep).
 *  Reachable from the Mach exception-handler thread: no malloc, no stdio except abort paths.
 */

#include "mmio_bus.h"
#include "machine_profile.h"
#include "ns_diagnostics_gate.h"
#if defined(__APPLE__)
#include <os/lock.h>
#else
#include <pthread.h>
#endif
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <algorithm>

// ---------------------------------------------------------------------------
// S37 instruments (milestone #37 Phase 1) — read-only, gated, default-off.
// Two tracers share this TU because it is the one machine-layer source linked
// into BOTH the emulator and the device unit tests, and already carries stdio.
//
//   Instrument A — NS_M18_MMIO_PC_TRACE : MMIO access -> guest PC (below, in
//                  MMIOBusRead/Write).
//   Instrument B — NS_M18_IRQ_TRACE     : the device-IRQ chain, stage by stage
//                  (ns_m18_irq_trace, called from dev_via6522 + sheepshaver_glue).
//
// The guest PC is NOT the host arm PC at the MMIO fault. The 68k DR PC in
// gpr(24) is current, but the PPC PC in regs().pc is only block-entry granular;
// nested JIT/NDRV calls can therefore leave PPC/LR naming an outer dispatcher.
// Those live in the CPU object, which is owned by sheepshaver_glue.cpp; we reach
// them through the weak accessors below (strong overrides in the glue). Builds
// without the glue (rom-harness, unit tests) link the inert weak stubs — and the
// instruments are default-off there anyway, so output is never produced.
// ---------------------------------------------------------------------------
extern "C" __attribute__((weak)) uint32_t ns_m18_guest_pc_68k(void) { return 0; }
extern "C" __attribute__((weak)) uint32_t ns_m18_guest_pc_ppc(void) { return 0; }
extern "C" __attribute__((weak)) uint32_t ns_m18_guest_lr_ppc(void) { return 0; }
extern "C" __attribute__((weak)) uint32_t ns_m18_guest_msr_ppc(void) { return 0; }
extern "C" __attribute__((weak)) int ns_m18_cpu_ext_pending(void) { return -1; }
extern "C" __attribute__((weak)) unsigned ns_m18_cpu_execute_depth(void) { return 0; }
extern "C" __attribute__((weak)) uint32_t ns_m18_pic_cuda_state(void) { return 0xffffffffu; }
extern "C" __attribute__((weak)) uint32_t ns_m18_pic_arb_state(void) { return 0xffffffffu; }
extern "C" __attribute__((weak)) uint32_t ns_m18_pci_inta2_state(void) { return 0xffffffffu; }
extern "C" __attribute__((weak)) uint32_t ns_m18_v0213_irq_cell(unsigned) { return 0xffffffffu; }

// Instrument A gate. Env forms: "1"/"all" = every access; "LO:HI" or "LO-HI"
// (hex, 0x optional) = only addresses in [LO,HI) — bounds the spam to e.g. the
// VIA region. -1 = unparsed, 0 = off, 1 = on.
static int      s_mmio_pc_trace = -1;
static uint32_t s_mmio_pc_lo = 0, s_mmio_pc_hi = 0xFFFFFFFFu;

static void mmio_pc_trace_init(void)
{
	const char *e = getenv("NS_M18_MMIO_PC_TRACE");
	if (!e || !e[0] || (e[0] == '0' && e[1] == 0)) { s_mmio_pc_trace = 0; return; }
	s_mmio_pc_trace = 1;
	// Optional range: find ':' or '-' separating two hex addresses.
	const char *sep = strpbrk(e, ":-");
	if (sep && sep != e) {
		s_mmio_pc_lo = (uint32_t)strtoul(e, NULL, 16);
		s_mmio_pc_hi = (uint32_t)strtoul(sep + 1, NULL, 16);
		if (s_mmio_pc_hi <= s_mmio_pc_lo) s_mmio_pc_hi = 0xFFFFFFFFu;
		fprintf(stderr, "[MMIO-PC] Instrument A armed, filter 0x%08x-0x%08x\n",
		        s_mmio_pc_lo, s_mmio_pc_hi);
	} else {
		fprintf(stderr, "[MMIO-PC] Instrument A armed, all device accesses\n");
	}
}

static void mmio_pc_trace_emit(const char *dev, uint32_t addr, uint32_t base,
                               unsigned size, int is_write, uint64_t val)
{
	if (s_mmio_pc_trace < 0) mmio_pc_trace_init();
	if (s_mmio_pc_trace != 1) return;
	if (addr < s_mmio_pc_lo || addr >= s_mmio_pc_hi) return;
	/*
	 * These are architectural snapshots, not an exact fault instruction. PPC
	 * state is committed at block entries, so a nested native-driver call may
	 * report its outer DoDriverIO dispatcher in both pcppc and LR. Keeping both
	 * values is still useful for grouping accesses, but prevents a later agent
	 * from forging an inner compare/mask from a stale dispatcher address.
	 */
	fprintf(stderr, "[MMIO-PC] %s %-8s +0x%03x (0x%08x) sz%u val=0x%0*llx "
	        "pc68k=0x%08x pcppc=0x%08x lrppc=0x%08x\n",
	        is_write ? "WR" : "RD", dev ? dev : "?", addr - base, addr, size,
	        (int)(size * 2), (unsigned long long)val,
	        ns_m18_guest_pc_68k(), ns_m18_guest_pc_ppc(), ns_m18_guest_lr_ppc());
}

// Instrument B gate + emitter. Called from the IRQ-chain stage sites. `stage` is
// a static label; `val`/`aux` carry stage-specific values (e.g. the IFR byte, a
// running counter). Reads the guest PC so each stage is pinned to a 68k poll.
static int s_irq_trace = -1;

extern "C" void ns_m18_irq_trace(const char *stage, uint32_t val, uint32_t aux)
{
	if (s_irq_trace < 0) {
		const char *e = getenv("NS_M18_IRQ_TRACE");
		s_irq_trace = (e && e[0] && e[0] != '0') ? 1 : 0;
		if (s_irq_trace) fprintf(stderr, "[IRQ-TRACE] Instrument B armed\n");
	}
	if (s_irq_trace != 1) return;
	fprintf(stderr, "[IRQ-TRACE] %-14s val=0x%08x aux=0x%08x pc68k=0x%08x\n",
	        stage, val, aux, ns_m18_guest_pc_68k());
}

/* #3161: thread-local active-access guest PC context.  Pushed by each MMIO
 * dispatch route (Mach fault, patched thunk, guarded direct site, interpreter)
 * around its device bus call, so device diagnostics get the exact issuing PPC
 * instruction PC without arming NS_DOBS_TRACK_PC. */
static thread_local MMIOAccessPCState s_mmio_access_pc = { 0, NULL, false };

extern "C" volatile uint32_t ns_device_access_pc_16b_consumers = 0;

extern "C" void ns_device_access_pc_16b_consumer_acquire(void)
{
	__atomic_add_fetch(&ns_device_access_pc_16b_consumers, 1u, __ATOMIC_RELAXED);
}

extern "C" void ns_device_access_pc_16b_consumer_release(void)
{
	__atomic_sub_fetch(&ns_device_access_pc_16b_consumers, 1u, __ATOMIC_RELAXED);
}

extern "C" void ns_device_access_pc_push(uint32_t pc, const char *kind,
                                         MMIOAccessPCState *saved)
{
	if (saved)
		*saved = s_mmio_access_pc;
	s_mmio_access_pc.pc = pc;
	s_mmio_access_pc.kind = kind;
	s_mmio_access_pc.active = true;
}

extern "C" void ns_device_access_pc_pop(const MMIOAccessPCState *saved)
{
	if (saved)
		s_mmio_access_pc = *saved;
	else {
		s_mmio_access_pc.pc = 0;
		s_mmio_access_pc.kind = NULL;
		s_mmio_access_pc.active = false;
	}
}

extern "C" uint32_t ns_device_access_guest_pc(const char **kind_out)
{
	if (s_mmio_access_pc.active) {
		if (kind_out)
			*kind_out = s_mmio_access_pc.kind ? s_mmio_access_pc.kind : "unknown";
		return s_mmio_access_pc.pc;
	}
	const uint32_t arch = ns_m18_guest_pc_ppc();
	if (arch != 0) {
		if (kind_out)
			*kind_out = "arch";
		return arch;
	}
	if (kind_out)
		*kind_out = "none";
	return 0;
}

// #3493: per-region locks are non-recursive, never held across sleep or condvars,
// and acquired on every MMIO/ATA PIO access. os_unfair_lock avoids pthread_mutex
// overhead on Apple while preserving cross-thread MMIOBusWithRegion mutual exclusion.
#if defined(__APPLE__)
typedef os_unfair_lock mmio_region_lock_t;
static inline void mmio_region_lock_init(mmio_region_lock_t *l) { *l = OS_UNFAIR_LOCK_INIT; }
static inline bool mmio_region_lock_destroy(mmio_region_lock_t *l)
{
	// Preserve pthread_mutex_destroy's EBUSY contract if a caller still holds the lock.
	if (!os_unfair_lock_trylock(l))
		return false;
	os_unfair_lock_unlock(l);
	*l = OS_UNFAIR_LOCK_INIT;
	return true;
}
static inline void mmio_region_lock(mmio_region_lock_t *l) { os_unfair_lock_lock(l); }
static inline bool mmio_region_trylock(mmio_region_lock_t *l) { return os_unfair_lock_trylock(l); }
static inline void mmio_region_unlock(mmio_region_lock_t *l) { os_unfair_lock_unlock(l); }
#else
typedef pthread_mutex_t mmio_region_lock_t;
static inline void mmio_region_lock_init(mmio_region_lock_t *l) { pthread_mutex_init(l, NULL); }
static inline bool mmio_region_lock_destroy(mmio_region_lock_t *l) { return pthread_mutex_destroy(l) == 0; }
static inline void mmio_region_lock(mmio_region_lock_t *l) { pthread_mutex_lock(l); }
static inline bool mmio_region_trylock(mmio_region_lock_t *l) { return pthread_mutex_trylock(l) == 0; }
static inline void mmio_region_unlock(mmio_region_lock_t *l) { pthread_mutex_unlock(l); }
#endif

struct MMIORegion {
	uint32_t base, size;
	MMIORegionKind kind;
	const MMIODevice *dev;
	mmio_region_lock_t lock;
	MMIORegionLockRank rank;
	MMIORegionStats stats;       // mutated under lock (jit_faults/backpatches: __atomic)
	uint32_t idle_streak;
	uint8_t active;              // atomic 0/1; 1 for normal registrations, toggled for reserved
	bool reserved;               // true if pre-reserved via MMIOBusReserveSparse
	int sparse_idx;              // index into mmio_sparse_lo/hi, or -1 if non-sparse
	void *active_opaque;         // protected by lock; passed to handlers when reserved
};

static constexpr int kMMIOLockStackMax = 16;
struct MMIOLockStack {
	const void *regions[kMMIOLockStackMax];
	MMIORegionLockRank ranks[kMMIOLockStackMax];
	const char *names[kMMIOLockStackMax];
	int depth;
};
static thread_local MMIOLockStack s_mmio_lock_stack = {};

// A violation is a latent deadlock, not one that has happened: diagnostics builds
// abort so tests and developers see the first bad edge, release builds must not end
// a user's Mac over it, so they log the first one and carry on. That does not make
// the access safe: a real deadlock, or the abort os_unfair_lock raises itself on a
// recursive lock, can still follow.
// write(2), not stdio: this can run on the Mach exception thread while the thread
// that faulted is stopped holding the stderr lock.
#if NS_ENABLE_DIAGNOSTICS
#define MMIO_LOCK_RANK_TAG "[MMIO-LOCK-RANK] FATAL: "
#else
#define MMIO_LOCK_RANK_TAG "[MMIO-LOCK-RANK] WARNING (reported once): "
#endif
static void mmio_lock_rank_violation(const char *format, ...)
	__attribute__((format(printf, 1, 2)));
static void mmio_lock_rank_violation(const char *format, ...)
{
#if !NS_ENABLE_DIAGNOSTICS
	static bool reported = false;
	if (__atomic_exchange_n(&reported, true, __ATOMIC_RELAXED))
		return;
#endif
	char line[256];
	va_list args;
	va_start(args, format);
	const int n = vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	if (n > 0) {
		const size_t len = std::min((size_t)n, sizeof(line) - 1);
		ssize_t ignored = write(STDERR_FILENO, line, len);
		(void)ignored;
	}
#if NS_ENABLE_DIAGNOSTICS
	abort();
#endif
}

static void mmio_lock_rank_check_and_push(const void *region_id,
                                         MMIORegionLockRank rank,
                                         const char *name)
{
	for (int i = 0; i < s_mmio_lock_stack.depth; ++i) {
		if (s_mmio_lock_stack.regions[i] == region_id) {
			mmio_lock_rank_violation(
			        MMIO_LOCK_RANK_TAG "recursive lock acquisition on '%s'\n",
			        name ? name : "?");
			break;
		}
		const MMIORegionLockRank held = s_mmio_lock_stack.ranks[i];
		if (held != MMIO_LOCK_RANK_UNRANKED && rank != MMIO_LOCK_RANK_UNRANKED &&
		    rank <= held) {
			const char *held_name = s_mmio_lock_stack.names[i]
				? s_mmio_lock_stack.names[i] : "?";
			mmio_lock_rank_violation(
			        MMIO_LOCK_RANK_TAG "lock-rank inversion: holding '%s' "
			        "(rank=%d), attempted '%s' (rank=%d)\n",
			        held_name, (int)held, name ? name : "?", (int)rank);
			break;
		}
	}
	if (s_mmio_lock_stack.depth >= kMMIOLockStackMax) {
		mmio_lock_rank_violation(
		        MMIO_LOCK_RANK_TAG "lock nesting depth exceeded (%d)\n",
		        kMMIOLockStackMax);
		return;		// Release only: untracked, so the matching pop finds nothing
	}
	const int d = s_mmio_lock_stack.depth++;
	s_mmio_lock_stack.regions[d] = region_id;
	s_mmio_lock_stack.ranks[d] = rank;
	s_mmio_lock_stack.names[d] = name;
}

static void mmio_lock_rank_pop(const void *region_id)
{
	const int d = s_mmio_lock_stack.depth - 1;
	if (d < 0 || s_mmio_lock_stack.regions[d] != region_id) {
#if NS_ENABLE_DIAGNOSTICS
		mmio_lock_rank_violation(MMIO_LOCK_RANK_TAG "unbalanced lock release\n");
#endif
		return;
	}
	s_mmio_lock_stack.depth = d;
	s_mmio_lock_stack.regions[d] = nullptr;
	s_mmio_lock_stack.ranks[d] = MMIO_LOCK_RANK_UNRANKED;
	s_mmio_lock_stack.names[d] = nullptr;
}

static inline void mmio_region_lock_ranked(MMIORegion *r)
{
	mmio_lock_rank_check_and_push(r, r->rank, (r->dev && r->dev->name) ? r->dev->name : nullptr);
	mmio_region_lock(&r->lock);
}

static inline void mmio_region_unlock_ranked(MMIORegion *r)
{
	mmio_region_unlock(&r->lock);
	mmio_lock_rank_pop(r);
}

static MMIORegionLockRank infer_region_rank(const char *name)
{
	if (!name)
		return MMIO_LOCK_RANK_UNRANKED;
	if (strcmp(name, "ata-dbdma") == 0 ||
	    strcmp(name, "awacs-tx-dbdma") == 0 ||
	    strcmp(name, "awacs-rx-dbdma") == 0)
		return MMIO_LOCK_RANK_DBDMA;
	if (strcmp(name, "via6522") == 0)
		return MMIO_LOCK_RANK_VIA;
	if (strcmp(name, "dev-ata") == 0)
		return MMIO_LOCK_RANK_ATA;
	if (strcmp(name, "keylargo-gpio") == 0)
		return MMIO_LOCK_RANK_GPIO;
	if (strcmp(name, "dev-atapi") == 0 ||
	    strcmp(name, "dev-awacs") == 0 ||
	    strcmp(name, "scc8530") == 0 ||
	    strcmp(name, "usb-ohci") == 0 ||
	    strcmp(name, "newsheep-display") == 0 ||
	    strcmp(name, "ati-rage128-bar2-census") == 0 ||
	    strcmp(name, "gmac") == 0)
		return MMIO_LOCK_RANK_DEVICE;
	if (strcmp(name, "ati-rage128-bar1-io-alias") == 0)
		return MMIO_LOCK_RANK_ALIAS;
	if (strcmp(name, "openpic") == 0)
		return MMIO_LOCK_RANK_OPENPIC;
	return MMIO_LOCK_RANK_UNRANKED;
}

static MMIORegion regions[MMIO_MAX_REGIONS];
static int n_regions = 0;
static uint64_t s_mmio_bus_reset_epoch = 0;
// A later contained registration can become the owner of an existing address.
// Generation-tag cached indexes so optimization never bypasses that rule.
uint64_t g_mmio_bus_registry_generation = 1;
bool mmio_bus_active = false;
uint32_t mmio_bus_lo = 0, mmio_bus_hi = 0;
uint32_t mmio_sparse_lo[MMIO_MAX_SPARSE];
uint32_t mmio_sparse_hi[MMIO_MAX_SPARSE];
int mmio_sparse_count = 0;

struct MMIOAperture {
	uint32_t base, size; const char *label;
	/* #1620 T8 host-backing attestation; host_base == NULL means none. */
	uint32_t backed_base, backed_size; uint8_t *host_base;
};
static MMIOAperture apertures[MMIO_MAX_APERTURES];
static int n_apertures = 0;

#ifdef MACHINE_PROFILE_STANDALONE_TEST
/* It models an attested host aperture that becomes unresolved after staging.
 * This fixture is absent from production builds and does not alter the
 * production aperture contract. */
static unsigned aperture_host_span_fail_after_for_test = ~0u;
static unsigned aperture_host_span_calls_for_test = 0;
#endif

// ---------------------------------------------------------------------------
// HULL EARLY-OUT (#1151 BA).  The span predicates below are asked overwhelmingly
// often about addresses that are nowhere near a modeled device: the paged-MMU
// walker classifies every PTE fetch and every endpoint it resolves, and those
// physical addresses are ordinary RAM.  Each such query still walked the whole
// region table to conclude "absent".
//
// hull_lo/hull_hi is the union BOUNDING BOX over every registered trapped
// region (dense AND sparse -- unlike mmio_bus_lo/hi, which deliberately excludes
// sparse regions from the trap hull).  By construction every region satisfies
//     [base, base+size) subset of [hull_lo, hull_hi)
// so a span disjoint from [hull_lo, hull_hi) is disjoint from EVERY region.
// The early-out therefore returns exactly what a full scan would have returned;
// it is not an approximation, and the direction it can never get wrong is the
// one that matters: it can only ever answer "no region here", and it does so
// only after proving the span cannot reach any region's address range.
//
// Empty registry: hull_lo == hull_hi == 0, and the test below reports "outside"
// for every span, which is correct (nothing is registered).
// ---------------------------------------------------------------------------
static uint64_t mmio_hull_lo = 0, mmio_hull_hi = 0;
static uint64_t mmio_ap_hull_lo = 0, mmio_ap_hull_hi = 0;
uint64_t mmio_fast_clear_lo = 0;
static int s_span_hull = -1;
static int s_span_census = -1;

static void refresh_fast_clear_lo(void)
{
	if (s_span_hull != 1 || s_span_census != 0) {
		mmio_fast_clear_lo = 0;
		return;
	}
	uint64_t lo = 0x100000000ull;
	if (mmio_hull_lo < mmio_hull_hi && mmio_hull_lo < lo)
		lo = mmio_hull_lo;
	if (mmio_ap_hull_lo < mmio_ap_hull_hi && mmio_ap_hull_lo < lo)
		lo = mmio_ap_hull_lo;
	mmio_fast_clear_lo = lo;
}

static inline void hull_extend(uint64_t *lo, uint64_t *hi, uint32_t base, uint32_t size)
{
	const uint64_t b = base, e = (uint64_t)base + size;
	if (*lo >= *hi) { *lo = b; *hi = e; return; }
	if (b < *lo) *lo = b;
	if (e > *hi) *hi = e;
}

// Gate: GRADUATED to NewWorld-default-ON (#1151).  WHY: the hull early-out is
// one of the three span predicates whose combined A/B is recorded in
// docs/newworld-boot/I1151-GATES-COMBINED.md -- 3.03x guest instructions
// retired in the same wall-clock window, classifications per dispatch
// 41.46 -> 5.02, 0 MIXED verdicts and 0 byte-mismatches, with the block-shape
// control (insns_per_disp) unchanged at 1.41.  The four gates were validated
// AS ONE CONFIGURATION and sit on ONE dependency chain (NS_IJIT_CACHE's
// soundness is downstream of these predicates), so they graduate together.
// ALTERNATIVE REJECTED: flipping only the cache -- its correctness argument
// rests on the span predicates being the ones that were measured with it.
// THIS IS CPU, NOT PROGRESS: it does not move the #1151 park; the park
// signature is unchanged (verification boot on heavy-finder-v0227 x VM-ON).
// Explicit env still wins and NS_MMIO_SPAN_HULL=0 still opts out, preserving
// the A/B control.  Resolution is receipted unconditionally below and in the
// [CONFIG-FP] line, so "off" is distinguishable from "never evaluated".
static bool span_hull_enabled(void)
{
	if (s_span_hull < 0) {
		s_span_hull = MachineFrontierGate("NS_MMIO_SPAN_HULL") ? 1 : 0;
		fprintf(stderr, "[MMIO] span hull early-out armed=%d "
		        "(NS_MMIO_SPAN_HULL)\n", s_span_hull);
		refresh_fast_clear_lo();
	}
	return s_span_hull == 1;
}

void mmio_span_hull_set_for_test(int on) { s_span_hull = on ? 1 : 0; refresh_fast_clear_lo(); }

// True when [s_lo, s_hi) provably touches no registered region / aperture.
static inline bool span_outside_region_hull(uint64_t s_lo, uint64_t s_hi)
{ return s_hi <= mmio_hull_lo || s_lo >= mmio_hull_hi; }
static inline bool span_outside_aperture_hull(uint64_t s_lo, uint64_t s_hi)
{ return s_hi <= mmio_ap_hull_lo || s_lo >= mmio_ap_hull_hi; }

// ---------------------------------------------------------------------------
// CENSUS (#1151 BA), NS_MMIO_SPAN_CENSUS=1, default-off.  Answers "where do the
// span classifications come from, and what do they resolve to".  Counters only;
// no allocation, no formatting, no lock -- the emulator is single-threaded on
// this path (the same path the profile attributes to these functions).
// ---------------------------------------------------------------------------
struct MMIOSpanCensus {
	uint64_t owner_calls, owner_absent, owner_mixed, owner_resolved;
	uint64_t owner_hull_out;          // would the hull early-out have answered?
	uint64_t inter_calls, inter_true, inter_hull_out;
	uint64_t ap_calls, ap_true, ap_hull_out;
	uint64_t classify_calls, current_calls, resolve_calls;
};
static MMIOSpanCensus g_span_census;
static bool span_census_dump_armed = false;

static void span_census_dump(void)
{
	const MMIOSpanCensus &c = g_span_census;
	fprintf(stderr,
	    "[MMIO-CENSUS] regions=%d apertures=%d hull=[0x%llx,0x%llx) "
	    "ap_hull=[0x%llx,0x%llx)\n",
	    n_regions, n_apertures,
	    (unsigned long long)mmio_hull_lo, (unsigned long long)mmio_hull_hi,
	    (unsigned long long)mmio_ap_hull_lo, (unsigned long long)mmio_ap_hull_hi);
	fprintf(stderr,
	    "[MMIO-CENSUS] uniform_owner calls=%llu absent=%llu mixed=%llu "
	    "resolved=%llu hull_out=%llu\n",
	    (unsigned long long)c.owner_calls, (unsigned long long)c.owner_absent,
	    (unsigned long long)c.owner_mixed, (unsigned long long)c.owner_resolved,
	    (unsigned long long)c.owner_hull_out);
	fprintf(stderr,
	    "[MMIO-CENSUS] span_intersects calls=%llu true=%llu hull_out=%llu\n",
	    (unsigned long long)c.inter_calls, (unsigned long long)c.inter_true,
	    (unsigned long long)c.inter_hull_out);
	fprintf(stderr,
	    "[MMIO-CENSUS] aperture_span calls=%llu true=%llu hull_out=%llu\n",
	    (unsigned long long)c.ap_calls, (unsigned long long)c.ap_true,
	    (unsigned long long)c.ap_hull_out);
	fprintf(stderr,
	    "[MMIO-CENSUS] entries classify=%llu resolve=%llu current=%llu\n",
	    (unsigned long long)c.classify_calls,
	    (unsigned long long)c.resolve_calls,
	    (unsigned long long)c.current_calls);
}

static bool span_census_enabled(void)
{
	if (s_span_census < 0) {
		const char *e = getenv("NS_MMIO_SPAN_CENSUS");
		s_span_census = (e && e[0] && e[0] != '0') ? 1 : 0;
		if (s_span_census && !span_census_dump_armed) {
			span_census_dump_armed = true;
			atexit(span_census_dump);
			fprintf(stderr, "[MMIO] span census armed (NS_MMIO_SPAN_CENSUS=1)\n");
		}
		refresh_fast_clear_lo();
	}
	return s_span_census == 1;
}

void mmio_span_census_snapshot_for_test(uint64_t *out, int n)
{
	const uint64_t v[] = { g_span_census.owner_calls, g_span_census.owner_absent,
	                       g_span_census.owner_mixed, g_span_census.owner_resolved,
	                       g_span_census.owner_hull_out, g_span_census.inter_calls,
	                       g_span_census.inter_true, g_span_census.inter_hull_out,
	                       g_span_census.ap_calls, g_span_census.ap_true,
	                       g_span_census.ap_hull_out, g_span_census.classify_calls,
	                       g_span_census.current_calls, g_span_census.resolve_calls };
	for (int i = 0; i < n && i < (int)(sizeof(v)/sizeof(v[0])); i++) out[i] = v[i];
}
void mmio_span_census_set_for_test(int on)
{
	s_span_census = on ? 1 : 0;
	if (on) memset(&g_span_census, 0, sizeof(g_span_census));
	refresh_fast_clear_lo();
}

bool MMIOApertureInRange(uint32_t addr)
{
	for (int i = 0; i < n_apertures; i++)
		if (addr - apertures[i].base < apertures[i].size) return true;
	return false;
}

// Span form of the aperture test: one pass over the aperture registry instead
// of one pass per byte. Apertures are plain address ranges with no handler, so
// "any byte in range" is exactly "any aperture intersects the span".
bool MMIOApertureSpanInRange(uint32_t addr, unsigned size)
{
	if (!size)
		return false;
	if ((uint64_t)addr + size > 0x100000000ull)
		return true;   // conservative, as in MMIOBusSpanIntersects
	const uint64_t s_lo = addr, s_hi = (uint64_t)addr + size;
	const bool outside = span_outside_aperture_hull(s_lo, s_hi);
	const bool census = span_census_enabled();
	if (census) {
		g_span_census.ap_calls++;
		if (outside) g_span_census.ap_hull_out++;
	}
	if (outside && span_hull_enabled())
		return false;
	for (int i = 0; i < n_apertures; i++) {
		const uint64_t a_lo = apertures[i].base;
		if (a_lo < s_hi && s_lo < a_lo + apertures[i].size) {
			if (census) g_span_census.ap_true++;
			return true;
		}
	}
	return false;
}

void (*mmio_registry_change_hook)(void) = nullptr;
static inline void mmio_registry_changed(void)
{
	refresh_fast_clear_lo();
	if (mmio_registry_change_hook)
		mmio_registry_change_hook();
}

bool MMIOSpanFullyClaimed(uint32_t addr, unsigned size)
{
	if (!size || (uint64_t)addr + size > 0x100000000ull)
		return false;
	/* Sweep: advance past whichever claim covers the cursor; a byte no claim covers ends it.
	 * Terminates because each step either advances the cursor or returns. */
	uint64_t pos = addr;
	const uint64_t end = (uint64_t)addr + size;
	while (pos < end) {
		uint64_t next = pos;
		for (int i = 0; i < n_apertures; i++) {
			const uint64_t lo = apertures[i].base, hi = lo + apertures[i].size;
			if (lo <= pos && pos < hi && hi > next) next = hi;
		}
		if (mmio_bus_active) {
			for (int i = 0; i < n_regions; i++) {
				if (__atomic_load_n(&regions[i].active, __ATOMIC_ACQUIRE) == 0)
					continue;
				const uint64_t lo = regions[i].base, hi = lo + regions[i].size;
				if (lo <= pos && pos < hi && hi > next) next = hi;
			}
		}
		if (next == pos)
			return false;
		pos = next;
	}
	return true;
}

static bool region_has_partial_overlap(uint32_t base, uint32_t size)
{
	const uint32_t nb = base, ne = base + size;
	// Check ALL slots (including disarmed reserved slots) so later registrations
	// cannot partially overlap a reserved device window.
	for (int i = 0; i < n_regions; i++) {
		const uint32_t b = regions[i].base, e = b + regions[i].size;
		const bool disjoint = (ne <= b) || (nb >= e);
		const bool contained = (nb >= b && ne <= e) || (b >= nb && e <= ne);
		if (!disjoint && !contained)
			return true;
	}
	return false;
}

bool MMIOBusRegister(uint32_t base, uint32_t size, MMIORegionKind kind, const MMIODevice *dev)
{
	return MMIOBusRegisterRanked(base, size, kind, dev,
	                             infer_region_rank(dev ? dev->name : nullptr));
}

bool MMIOBusRegisterRanked(uint32_t base, uint32_t size, MMIORegionKind kind,
                           const MMIODevice *dev, MMIORegionLockRank rank)
{
	if (mmio_bus_active) {
#ifdef NS_MMIO_ASSERT_STATIC_REGISTRATION
		assert(!mmio_bus_active);
#endif
		fprintf(stderr, "[MMIO] registration refused: bus already active device=%s\n",
		        dev && dev->name ? dev->name : "(unnamed)");
		return false;
	}
	if (size == 0 || !dev) return false;

	// MMIO_APERTURE: real guest RAM — record in a separate registry only.
	// Must NOT enter the trap hull (mmio_bus_lo/hi) or the dispatch table.
	if (kind == MMIO_APERTURE) {
		if (n_apertures >= MMIO_MAX_APERTURES) return false;
		apertures[n_apertures++] = { base, size, dev->name, 0, 0, nullptr };
		hull_extend(&mmio_ap_hull_lo, &mmio_ap_hull_hi, base, size);
		mmio_registry_changed();
		return true;
	}

	if (n_regions >= MMIO_MAX_REGIONS) {
		fprintf(stderr, "[MMIO] registration refused: region capacity=%d device=%s\n",
		        MMIO_MAX_REGIONS, dev->name ? dev->name : "(unnamed)");
		return false;
	}
	if (!dev->read || !dev->write ||
	    (uint64_t)base + size > 0x100000000ull)
		return false;
	if (kind == MMIO_TRAPPED_SPARSE &&
	    mmio_sparse_count >= MMIO_MAX_SPARSE)
		return false;
	if (region_has_partial_overlap(base, size))
		return false;
	MMIORegion *r = &regions[n_regions++];
	r->base = base; r->size = size; r->kind = kind; r->dev = dev;
	mmio_region_lock_init(&r->lock);
	r->rank = rank;
	memset(&r->stats, 0, sizeof(r->stats));
	r->idle_streak = 0;
	r->reserved = false;
	r->active_opaque = nullptr;
	__atomic_store_n(&r->active, 1, __ATOMIC_RELAXED);
	hull_extend(&mmio_hull_lo, &mmio_hull_hi, base, size);
	__atomic_add_fetch(&g_mmio_bus_registry_generation, 1, __ATOMIC_RELEASE);
	if (kind == MMIO_TRAPPED_SPARSE) {
		const int s = mmio_sparse_count;
		r->sparse_idx = s;
		mmio_sparse_lo[s] = base;
		__atomic_store_n(&mmio_sparse_hi[s], base + size, __ATOMIC_RELEASE);
		__atomic_store_n(&mmio_sparse_count, s + 1, __ATOMIC_RELEASE);
	} else {
		r->sparse_idx = -1;
		if (mmio_bus_lo == mmio_bus_hi) {
			mmio_bus_lo = base;
			mmio_bus_hi = base + size;
		} else {
			if (base < mmio_bus_lo) mmio_bus_lo = base;
			if (base + size > mmio_bus_hi) mmio_bus_hi = base + size;
		}
	}
	mmio_registry_changed();
	return true;
}

int MMIOBusReserveSparse(uint32_t base, uint32_t size, const MMIODevice *dev)
{
	if (mmio_bus_active) {
#ifdef NS_MMIO_ASSERT_STATIC_REGISTRATION
		assert(!mmio_bus_active);
#endif
		fprintf(stderr, "[MMIO] sparse reserve refused: bus already active device=%s\n",
		        dev && dev->name ? dev->name : "(unnamed)");
		return -1;
	}
	if (size == 0 || !dev || !dev->read || !dev->write ||
	    (uint64_t)base + size > 0x100000000ull)
		return -1;
	if (n_regions >= MMIO_MAX_REGIONS) {
		fprintf(stderr, "[MMIO] registration refused: region capacity=%d device=%s\n",
		        MMIO_MAX_REGIONS, dev->name ? dev->name : "(unnamed)");
		return -1;
	}
	if (mmio_sparse_count >= MMIO_MAX_SPARSE)
		return -1;
	if (region_has_partial_overlap(base, size))
		return -1;

	const int slot = n_regions++;
	const int s = mmio_sparse_count;
	MMIORegion *r = &regions[slot];
	r->base = base;
	r->size = size;
	r->kind = MMIO_TRAPPED_SPARSE;
	r->dev = dev;
	mmio_region_lock_init(&r->lock);
	r->rank = infer_region_rank(dev->name);
	memset(&r->stats, 0, sizeof(r->stats));
	r->idle_streak = 0;
	r->reserved = true;
	r->sparse_idx = s;
	r->active_opaque = nullptr;
	__atomic_store_n(&r->active, 0, __ATOMIC_RELEASE);

	// Extend hull ONCE at reservation so mmio_fast_clear_lo stays valid
	// across arm/disarm transitions without mutating hull bounds live.
	hull_extend(&mmio_hull_lo, &mmio_hull_hi, base, size);
	mmio_sparse_lo[s] = base;
	__atomic_store_n(&mmio_sparse_hi[s], base, __ATOMIC_RELEASE);
	__atomic_store_n(&mmio_sparse_count, s + 1, __ATOMIC_RELEASE);
	__atomic_add_fetch(&g_mmio_bus_registry_generation, 1, __ATOMIC_RELEASE);
	mmio_registry_changed();
	return slot;
}

bool MMIOBusSetReservedActive(int slot, bool active, void *opaque)
{
	if (slot < 0 || slot >= n_regions)
		return false;
	MMIORegion *r = &regions[slot];
	if (!r->reserved || r->sparse_idx < 0 || r->sparse_idx >= mmio_sparse_count)
		return false;
	mmio_region_lock_ranked(r);
	r->active_opaque = active ? opaque : nullptr;
	__atomic_store_n(&r->active, active ? 1 : 0, __ATOMIC_RELEASE);
	__atomic_store_n(&mmio_sparse_hi[r->sparse_idx],
	                 active ? (r->base + r->size) : r->base, __ATOMIC_RELEASE);
	__atomic_add_fetch(&g_mmio_bus_registry_generation, 1, __ATOMIC_RELEASE);
	mmio_registry_changed();
	mmio_region_unlock_ranked(r);
	return true;
}

MMIORegionLockRank MMIOBusRegionRank(int region_index)
{
	if (region_index < 0 || region_index >= n_regions)
		return MMIO_LOCK_RANK_UNRANKED;
	return regions[region_index].rank;
}

bool MMIOBusUnregisterLast(const MMIODevice *dev)
{
    if (!n_regions || regions[n_regions-1].dev != dev || regions[n_regions-1].reserved) return false;
    MMIORegion &r=regions[n_regions-1];
    if (!mmio_region_lock_destroy(&r.lock)) return false;
    if (r.kind==MMIO_TRAPPED_SPARSE) --mmio_sparse_count;
    --n_regions; __atomic_add_fetch(&g_mmio_bus_registry_generation, 1, __ATOMIC_RELEASE);
    mmio_bus_lo=mmio_bus_hi=mmio_hull_lo=mmio_hull_hi=0;
    for (int i=0;i<n_regions;++i) {
        hull_extend(&mmio_hull_lo,&mmio_hull_hi,regions[i].base,regions[i].size);
        if (regions[i].kind!=MMIO_TRAPPED_SPARSE) {
            if (mmio_bus_lo==mmio_bus_hi) {mmio_bus_lo=regions[i].base;mmio_bus_hi=regions[i].base+regions[i].size;}
            else {mmio_bus_lo=std::min(mmio_bus_lo,regions[i].base);mmio_bus_hi=std::max(mmio_bus_hi,regions[i].base+regions[i].size);}
        }
    }
    mmio_bus_active=mmio_bus_active && n_regions>0;
    mmio_registry_changed();
    return true;
}

void MMIOBusActivate(void) { mmio_bus_active = (n_regions > 0); mmio_registry_changed(); }

void MMIOBusReset(void)
{
#if NS_ENABLE_DIAGNOSTICS
	assert(s_mmio_lock_stack.depth == 0);
#endif
	for (int i = 0; i < n_regions; ++i) {
		(void)mmio_region_lock_destroy(&regions[i].lock);
	}
	memset(regions, 0, sizeof(regions));
	n_regions = 0;
	memset(apertures, 0, sizeof(apertures));
	n_apertures = 0;
	mmio_bus_active = false;
	mmio_bus_lo = mmio_bus_hi = 0;
	mmio_hull_lo = mmio_hull_hi = 0;
	mmio_ap_hull_lo = mmio_ap_hull_hi = 0;
	mmio_fast_clear_lo = 0;
	memset(mmio_sparse_lo, 0, sizeof(mmio_sparse_lo));
	memset(mmio_sparse_hi, 0, sizeof(mmio_sparse_hi));
	__atomic_store_n(&mmio_sparse_count, 0, __ATOMIC_RELEASE);
	++s_mmio_bus_reset_epoch;
	__atomic_add_fetch(&g_mmio_bus_registry_generation, 1, __ATOMIC_RELEASE);
	mmio_registry_changed();
}

uint64_t MMIOBusResetEpoch(void)
{
	return s_mmio_bus_reset_epoch;
}

bool MMIOApertureSetHostBacking(uint32_t base, uint32_t size, uint8_t *host_base)
{
	if (!size || !host_base || (uint64_t)base + size > 0x100000000ull)
		return false;
	/* A trapped region owns overlaps; attesting bytes a device handler also
	 * claims would let a direct accessor bypass that device. */
	for (int i = 0; i < n_regions; i++) {
		if (__atomic_load_n(&regions[i].active, __ATOMIC_ACQUIRE) == 0)
			continue;
		const uint64_t r_lo = regions[i].base, r_hi = r_lo + regions[i].size;
		if (r_lo < (uint64_t)base + size && base < r_hi)
			return false;
	}
	for (int i = 0; i < n_apertures; i++) {
		MMIOAperture &a = apertures[i];
		if (base >= a.base && (uint64_t)base + size <= (uint64_t)a.base + a.size) {
			if (a.host_base)
				return false;   // once per aperture
			a.backed_base = base;
			a.backed_size = size;
			a.host_base = host_base;
			return true;
		}
	}
	return false;
}

bool MMIOApertureHostSpan(uint32_t addr, unsigned size, uint8_t **out_host,
                          int *out_index)
{
	if (!size || (uint64_t)addr + size > 0x100000000ull)
		return false;
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	if (aperture_host_span_calls_for_test++ >=
	    aperture_host_span_fail_after_for_test)
		return false;
#endif
	for (int i = 0; i < n_apertures; i++) {
		const MMIOAperture &a = apertures[i];
		if (!a.host_base || addr < a.backed_base ||
		    (uint64_t)addr + size > (uint64_t)a.backed_base + a.backed_size)
			continue;
		if (out_host)
			*out_host = a.host_base + (addr - a.backed_base);
		if (out_index)
			*out_index = i;
		return true;
	}
	return false;
}

#ifdef MACHINE_PROFILE_STANDALONE_TEST
void MMIOApertureHostSpanFailAfterForTest(unsigned successful_calls)
{
	aperture_host_span_fail_after_for_test = successful_calls;
	aperture_host_span_calls_for_test = 0;
}

unsigned MMIOApertureHostSpanCallsForTest(void)
{
	return aperture_host_span_calls_for_test;
}
#endif

int MMIOBusLookup(uint32_t addr)
{
	int best = -1; uint32_t best_size = 0xFFFFFFFFu;
	for (int i = 0; i < n_regions; i++) {
		if (__atomic_load_n(&regions[i].active, __ATOMIC_ACQUIRE) == 0)
			continue;
		if (addr - regions[i].base < regions[i].size && regions[i].size < best_size) {
			best = i; best_size = regions[i].size;
		}
	}
	return best;
}

// ---------------------------------------------------------------------------
// Span-at-a-time region resolution (#1151 AY).
//
// WHAT THE PER-BYTE STRUCTURE GUARANTEED, AND WHY COLLAPSING IT IS SAFE.
// Every per-byte MMIOBusLookup() call in this file's span predicates
// (MMIOBusClassifySpan, MMIOBusResolvedSpanCurrent) is a PURE OWNERSHIP QUERY:
// it reads the static registry and touches no device. Device dispatch is, and
// remains, exactly one region_read()/region_write() per architectural access,
// taken after the predicate agrees. So the per-byte loop is not per-byte
// DISPATCH and carries no ordering or side-effect obligation; it exists only to
// answer "does every byte of this span have the same most-specific owner?".
// Collapsing it changes cost, not semantics, and the differential unit test
// (test_mmio_span_scan.cpp) proves the two implementations agree pointwise.
//
// Per-byte dispatch IS preserved where it is load-bearing: MMIOBusRead/Write
// still resolve and lock per access, MMIOAliasRead/Write still re-enter the bus
// so the target region's lock is the only lock, and the JIT/interpreter still
// perform one device transaction per architectural access. No region opts out
// of the fast predicate, because no region ever saw a per-byte transaction.
//
// The ordering rule replicated below is MMIOBusLookup's exactly: among regions
// containing an address the winner is the SMALLEST, ties broken by the LOWEST
// registration index (the loop above only replaces `best` on strictly smaller).
// Registration forbids partial overlap, so regions are pairwise nested or
// disjoint, but the algorithm does not rely on that.
//
// One pass computes two minima under that order:
//   K = best region CONTAINING addr          (== MMIOBusLookup(addr))
//   B = best region INTERSECTING [addr,size)
// The span is uniformly owned by K iff K == B and the span lies inside K.
//   - If some j beating K intersects the span, j contains some byte b, so
//     owner(b) beats K and differs from K  -> B != K catches it.
//   - If no j beating K intersects, every byte inside K resolves to K.
//   - The containment test catches bytes that fall outside K entirely
//     (e.g. K = [0,4), span [2,6) with no other region).
// A span is uniformly ABSENT iff B < 0.
//
// MUTATION NOTE. Dropping the "contains the first byte" guard on K is a
// PROVEN-EQUIVALENT mutant, not a test gap: with the guard removed K collapses
// to B, and the containment test then still yields the same verdict for every
// input GIVEN the registration invariant that regions are nested or disjoint.
// The guard is kept deliberately so the algorithm stays correct if that
// invariant is ever relaxed; the differential test kills every other mutation
// tried (size ordering, index tie-break, containment, K!=B, both intersection
// bounds). See docs/newworld-boot/I1151-MMIO-SPAN-LOOKUP.md.
// ---------------------------------------------------------------------------

#define MMIO_SPAN_MIXED (-2)

// True when region j wins over the current best k (k < 0 means "no best yet").
static inline bool region_beats(int j, uint32_t sj, int k, uint32_t sk)
{
	return k < 0 || sj < sk || (sj == sk && j < k);
}

// Legacy per-byte reference implementation, retained as the differential
// oracle and as the runtime fallback when the fast path is not armed.
static int span_uniform_owner_legacy(uint32_t addr, unsigned size)
{
	if (span_hull_enabled() &&
	    span_outside_region_hull(addr, (uint64_t)addr + size))
		return -1;
	const int owner = MMIOBusLookup(addr);
	for (unsigned i = 1; i < size; ++i)
		if (MMIOBusLookup(addr + i) != owner)
			return MMIO_SPAN_MIXED;
	return owner;
}

static int span_uniform_owner_fast(uint32_t addr, unsigned size)
{
	const uint64_t s_lo = addr, s_hi = (uint64_t)addr + size;
	if (span_hull_enabled() && span_outside_region_hull(s_lo, s_hi))
		return -1;
	int k = -1; uint32_t k_size = 0;
	int b = -1; uint32_t b_size = 0;
	for (int i = 0; i < n_regions; i++) {
		if (__atomic_load_n(&regions[i].active, __ATOMIC_ACQUIRE) == 0)
			continue;
		const uint64_t r_lo = regions[i].base;
		const uint64_t r_hi = r_lo + regions[i].size;
		if (r_lo >= s_hi || s_lo >= r_hi)
			continue;                       // disjoint from the span
		const uint32_t sz = regions[i].size;
		if (region_beats(i, sz, b, b_size)) { b = i; b_size = sz; }
		// The disjointness filter above already established s_lo < r_hi, so
		// "contains the first byte" reduces to s_lo >= r_lo here.
		if (s_lo >= r_lo && region_beats(i, sz, k, k_size)) { k = i; k_size = sz; }
	}
	if (b < 0)
		return -1;                          // no region touches the span
	if (k != b)
		return MMIO_SPAN_MIXED;
	if (s_lo < regions[k].base || s_hi > (uint64_t)regions[k].base + regions[k].size)
		return MMIO_SPAN_MIXED;             // span leaves its owner
	return k;
}

// Gate: GRADUATED to NewWorld-default-ON (#1151).  Same combined validation and
// same dependency chain as NS_MMIO_SPAN_HULL above -- see that comment for the
// evidence, the rejected alternative, and the CPU-not-progress caveat.
// NS_MMIO_SPAN_FAST=0 still opts out; resolution is receipted unconditionally.
static int s_span_fast = -1;

static bool span_fast_enabled(void)
{
	if (s_span_fast < 0) {
		s_span_fast = MachineFrontierGate("NS_MMIO_SPAN_FAST") ? 1 : 0;
		fprintf(stderr, "[MMIO] span-at-a-time region lookup armed=%d "
		        "(NS_MMIO_SPAN_FAST)\n", s_span_fast);
	}
	return s_span_fast == 1;
}

// Uniform most-specific owner of [addr, addr+size): >=0 owner index,
// -1 uniformly unowned, MMIO_SPAN_MIXED otherwise. Caller must have bounded
// size >= 1 and (uint64_t)addr + size <= 2^32.
// Task-0 diagnostic for #1198: names the two straddled owners the moment a
// span is rejected as MIXED, so a live boot can identify exactly which guest
// access hits the new (bd598e4c0) fail-closed refusal instead of the old
// silently-wrong first-byte-owner behavior. Default-off; env-gated so it never
// costs anything on a normal boot.
static void mixed_span_trace(uint32_t addr, unsigned size)
{
	static int s_on = -1;
	if (s_on < 0) s_on = getenv("NS_MMIO_SPAN_MIXED_TRACE") ? 1 : 0;
	if (!s_on) return;
	const int first_owner = MMIOBusLookup(addr);
	const int last_owner = MMIOBusLookup(addr + size - 1);
	fprintf(stderr, "[MMIO-MIXED] addr=0x%08x size=%u first_owner=%s(%d) last_owner=%s(%d)\n",
	        addr, size,
	        first_owner >= 0 ? regions[first_owner].dev->name : "<none>", first_owner,
	        last_owner >= 0 ? regions[last_owner].dev->name : "<none>", last_owner);
}

static int span_uniform_owner(uint32_t addr, unsigned size)
{
	const int r = span_fast_enabled() ? span_uniform_owner_fast(addr, size)
	                                  : span_uniform_owner_legacy(addr, size);
	if (r == MMIO_SPAN_MIXED)
		mixed_span_trace(addr, size);
	if (span_census_enabled()) {
		g_span_census.owner_calls++;
		if (span_outside_region_hull(addr, (uint64_t)addr + size))
			g_span_census.owner_hull_out++;
		if (r == -1) g_span_census.owner_absent++;
		else if (r == MMIO_SPAN_MIXED) g_span_census.owner_mixed++;
		else g_span_census.owner_resolved++;
	}
	return r;
}

// Test-only entry points for the differential harness (see test_mmio_span_scan).
int mmio_span_uniform_owner_fast_for_test(uint32_t addr, unsigned size)
{ return span_uniform_owner_fast(addr, size); }
int mmio_span_uniform_owner_legacy_for_test(uint32_t addr, unsigned size)
{ return span_uniform_owner_legacy(addr, size); }

bool MMIOBusSpanIntersects(uint32_t addr, unsigned size)
{
	if (!size)
		return false;
	// A wrapping span is a caller bug; these predicates gate "may I bypass the
	// device path", so answer conservatively rather than granting a bypass.
	if ((uint64_t)addr + size > 0x100000000ull)
		return true;
	const uint64_t s_lo = addr, s_hi = (uint64_t)addr + size;
	const bool outside = span_outside_region_hull(s_lo, s_hi);
	const bool census = span_census_enabled();
	if (census) {
		g_span_census.inter_calls++;
		if (outside) g_span_census.inter_hull_out++;
	}
	if (outside && span_hull_enabled())
		return false;
	if (!span_fast_enabled()) {
		for (unsigned i = 0; i < size; ++i)
			if (MMIOBusLookup(addr + i) >= 0) {
				if (census) g_span_census.inter_true++;
				return true;
			}
		return false;
	}
	for (int i = 0; i < n_regions; i++) {
		if (__atomic_load_n(&regions[i].active, __ATOMIC_ACQUIRE) == 0)
			continue;
		const uint64_t r_lo = regions[i].base;
		if (r_lo < s_hi && s_lo < r_lo + regions[i].size) {
			if (census) g_span_census.inter_true++;
			return true;
		}
	}
	return false;
}

static MMIORegion *lookup_or_die(uint32_t addr)
{
	int i = MMIOBusLookup(addr);
	if (i < 0) {
		fprintf(stderr, "[MMIO] FATAL: access to unregistered device address 0x%08x "
		        "(bus hull 0x%08x-0x%08x)\n", addr, mmio_bus_lo, mmio_bus_hi);
		abort();   // abort-loudly rule (MACHINE-LAYER-PLAN §2b / §6)
	}
	return &regions[i];
}

// Out-of-line abort for cpu_emulation.h's Mac2HostAddr guard (keeps stdio/stdlib
// out of that widely-included header). Reached only on a contract violation.
void mmio_mac2host_abort(uint32_t addr)
{
	fprintf(stderr, "[MMIO] FATAL: Mac2HostAddr(0x%08x) inside device space - "
	        "use MMIOBusRead/Write\n", addr);
	abort();
}

static MMIOBusIdleSleepFn s_idle_sleep_fn = NULL;   // #1981; written once at init
void MMIOBusSetIdleSleep(MMIOBusIdleSleepFn fn) { s_idle_sleep_fn = fn; }

static __attribute__((noinline)) void region_read_post_cold(
	const MMIORegion *r, uint32_t addr, unsigned size, uint64_t v, uint32_t streak)
{
	if (s_mmio_pc_trace != 0)
		mmio_pc_trace_emit(r->dev->name, addr, r->base, size, 0, v);   // S37 Instrument A
	if (streak) {
		if (s_idle_sleep_fn)
			s_idle_sleep_fn(MMIO_IDLE_SLEEP_US);   // #1981: same sleep, noted as guest idle
		else
			usleep(MMIO_IDLE_SLEEP_US);   // outside the lock; the power-management hook (§2b)
	}
}

static bool region_read_checked(MMIORegion *r, uint32_t addr, unsigned size, uint64_t *out)
{
	mmio_region_lock_ranked(r);
	if (__atomic_load_n(&r->active, __ATOMIC_ACQUIRE) == 0) {
		mmio_region_unlock_ranked(r);
		return false;
	}
	void *opaque = r->reserved ? r->active_opaque : r->dev->opaque;
	uint64_t v = r->dev->read(opaque, addr, size);
	r->stats.reads++;
	uint32_t streak = 0;
	if (__builtin_expect(r->dev->read_is_idle != NULL, 0)) {
		bool idle = r->dev->read_is_idle(opaque, addr, v);
		streak = idle ? ++r->idle_streak : (r->idle_streak = 0);
		if (idle && streak >= MMIO_IDLE_THRESHOLD) { r->idle_streak = 0; r->stats.idle_sleeps++; }
		else streak = 0;   // nonzero only when we crossed the threshold this call
	}
	mmio_region_unlock_ranked(r);
	// #3242: s_mmio_pc_trace initializes lazily from -1 on the first access;
	// checking != 0 inline avoids an out-of-line call on every PIO word when off.
	if (__builtin_expect(s_mmio_pc_trace != 0 || streak != 0, 0))
		region_read_post_cold(r, addr, size, v, streak);
	*out = v;
	return true;
}

static bool region_write_checked(MMIORegion *r, uint32_t addr, unsigned size, uint64_t value)
{
	mmio_region_lock_ranked(r);
	if (__atomic_load_n(&r->active, __ATOMIC_ACQUIRE) == 0) {
		mmio_region_unlock_ranked(r);
		return false;
	}
	void *opaque = r->reserved ? r->active_opaque : r->dev->opaque;
	r->dev->write(opaque, addr, size, value);
	r->stats.writes++;
	r->idle_streak = 0;
	mmio_region_unlock_ranked(r);
	if (__builtin_expect(s_mmio_pc_trace != 0, 0))
		mmio_pc_trace_emit(r->dev->name, addr, r->base, size, 1, value);   // S37 Instrument A
	return true;
}

uint64_t MMIOBusRead(uint32_t addr, unsigned size)
{
	MMIORegion *r = lookup_or_die(addr);
	uint64_t v = ~0ULL;
	if (!region_read_checked(r, addr, size, &v)) {
		int j = MMIOBusLookup(addr);
		if (j >= 0 && region_read_checked(&regions[j], addr, size, &v))
			return v;
		return ~0ULL;
	}
	return v;
}

void MMIOBusWrite(uint32_t addr, unsigned size, uint64_t value)
{
	MMIORegion *r = lookup_or_die(addr);
	if (!region_write_checked(r, addr, size, value)) {
		int j = MMIOBusLookup(addr);
		if (j >= 0)
			(void)region_write_checked(&regions[j], addr, size, value);
	}
}

uint64_t MMIOBusRegistryGeneration(void)
{
	return MMIOBusRegistryGenerationFast();
}

uint64_t MMIOBusReadResolved(int region_index, uint64_t generation,
                             uint32_t addr, unsigned size)
{
	if (generation != MMIOBusRegistryGenerationFast() || region_index < 0 || region_index >= n_regions ||
	    __atomic_load_n(&regions[region_index].active, __ATOMIC_ACQUIRE) == 0 ||
	    addr - regions[region_index].base >= regions[region_index].size)
		return MMIOBusRead(addr, size);
	uint64_t v = ~0ULL;
	if (!region_read_checked(&regions[region_index], addr, size, &v)) {
		int j = MMIOBusLookup(addr);
		if (j >= 0 && region_read_checked(&regions[j], addr, size, &v))
			return v;
		return ~0ULL;
	}
	return v;
}

void MMIOBusWriteResolved(int region_index, uint64_t generation,
                          uint32_t addr, unsigned size, uint64_t value)
{
	if (generation != MMIOBusRegistryGenerationFast() || region_index < 0 || region_index >= n_regions ||
	    __atomic_load_n(&regions[region_index].active, __ATOMIC_ACQUIRE) == 0 ||
	    addr - regions[region_index].base >= regions[region_index].size) {
		MMIOBusWrite(addr, size, value);
		return;
	}
	if (!region_write_checked(&regions[region_index], addr, size, value)) {
		int j = MMIOBusLookup(addr);
		if (j >= 0)
			(void)region_write_checked(&regions[j], addr, size, value);
	}
}

bool MMIOBusResolvedSpanCurrent(const MMIOResolvedSpan *span)
{
	if (span_census_enabled()) g_span_census.current_calls++;
	if (!span || span->generation_ != MMIOBusRegistryGenerationFast() ||
	    span->region_index_ < 0 || span->region_index_ >= n_regions ||
	    __atomic_load_n(&regions[span->region_index_].active, __ATOMIC_ACQUIRE) == 0 ||
	    (span->size_ != 1 && span->size_ != 2 && span->size_ != 4 && span->size_ != 8) ||
	    (uint64_t)span->addr_ + span->size_ > 0x100000000ull)
		return false;
	/* A broad region may contain a later, more-specific owner. Check every byte
	 * in the small architectural scalar span so a token cannot bridge that
	 * ownership boundary merely because its endpoints happen to agree. */
	return span_uniform_owner(span->addr_, span->size_) == span->region_index_;
}

MMIOBusSpanClass MMIOBusClassifySpan(uint32_t addr, unsigned size,
	                                  MMIOResolvedSpan *out)
{
	if (span_census_enabled()) g_span_census.classify_calls++;
	if (!size || size > 32 || (uint64_t)addr + size > 0x100000000ull)
		return MMIO_SPAN_INVALID;
	const int owner = span_uniform_owner(addr, size);
	if (owner == MMIO_SPAN_MIXED)
		return MMIO_SPAN_INVALID;
	if (owner < 0)
		return MMIO_SPAN_ABSENT;
	if (!out)
		return MMIO_SPAN_INVALID;
	*out = MMIOResolvedSpan(owner, MMIOBusRegistryGenerationFast(), addr, size);
	return MMIO_SPAN_RESOLVED;
}

bool MMIOBusResolveSpan(uint32_t addr, unsigned size, MMIOResolvedSpan *out)
{
	if (span_census_enabled()) g_span_census.resolve_calls++;
	if (size != 1 && size != 2 && size != 4 && size != 8)
		return false;
	return MMIOBusClassifySpan(addr, size, out) == MMIO_SPAN_RESOLVED;
}

bool MMIOBusReadResolvedStrict(const MMIOResolvedSpan *span, uint64_t *out_value)
{
	if (!out_value || !MMIOBusResolvedSpanCurrent(span))
		return false;
	return region_read_checked(&regions[span->region_index_], span->addr_, span->size_, out_value);
}

bool MMIOBusWriteResolvedStrict(const MMIOResolvedSpan *span, uint64_t value)
{
	if (!MMIOBusResolvedSpanCurrent(span))
		return false;
	return region_write_checked(&regions[span->region_index_], span->addr_, span->size_, value);
}

uint64_t MMIOAliasRead(void *opaque, uint32_t addr, unsigned size)
{
	MMIOAliasDevice *alias = (MMIOAliasDevice *)opaque;
	const uint32_t offset = addr - alias->alias_base;
	if (offset >= alias->size || size > alias->size - offset)
		return ~0ULL;
	/* Do not call the target model directly here: aliases are separately
	 * registered regions and have separate outer locks. Re-entering the bus
	 * makes timer and CPU access to one device share the target region's lock. */
	return MMIOBusRead(alias->target_base + offset, size);
}

void MMIOAliasWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	MMIOAliasDevice *alias = (MMIOAliasDevice *)opaque;
	const uint32_t offset = addr - alias->alias_base;
	if (offset >= alias->size || size > alias->size - offset)
		return;
	MMIOBusWrite(alias->target_base + offset, size, value);
}

bool MMIOBusWithRegion(uint32_t addr, void (*fn)(void *), void *opaque)
{
	int i = MMIOBusLookup(addr);
	if (i < 0) return false;
	mmio_region_lock_ranked(&regions[i]);
	if (__atomic_load_n(&regions[i].active, __ATOMIC_ACQUIRE) == 0) {
		mmio_region_unlock_ranked(&regions[i]);
		return false;
	}
	fn(opaque);
	mmio_region_unlock_ranked(&regions[i]);
	return true;
}

bool MMIOBusPinRegionLock(uint32_t base, uint32_t size, MMIOPinnedRegionLock *out)
{
	if (!out) return false;
	*out = MMIOPinnedRegionLock();
	// Cold-only exact match excludes a containing mac-io region. Registration
	// must be serialized here; the resulting observer never reads the registry.
	for (int i = 0; i < n_regions; ++i) {
		if (__atomic_load_n(&regions[i].active, __ATOMIC_ACQUIRE) == 0)
			continue;
		if (regions[i].base == base && regions[i].size == size) {
			out->lock_ = &regions[i].lock;
			out->region_ = &regions[i];
			out->rank_ = regions[i].rank;
			return true;
		}
	}
	return false;
}

bool MMIOBusTryPinnedRegion(const MMIOPinnedRegionLock &pin,
                           void (*fn)(void *), void *opaque)
{
	mmio_region_lock_t *lock = static_cast<mmio_region_lock_t *>(pin.lock_);
	if (!lock || !mmio_region_trylock(lock)) return false;
	const MMIORegion *r = static_cast<const MMIORegion *>(pin.region_);
	const char *name = (r && r->dev && r->dev->name) ? r->dev->name : nullptr;
	mmio_lock_rank_check_and_push(pin.region_, pin.rank_, name);
	fn(opaque);
	mmio_lock_rank_pop(pin.region_);
	mmio_region_unlock(lock);
	return true;
}

void MMIOBusCountJITFault(uint32_t addr)
{
	int i = MMIOBusLookup(addr);
	if (i >= 0) __atomic_add_fetch(&regions[i].stats.jit_faults, 1, __ATOMIC_RELAXED);
}

void MMIOBusCountBackpatch(uint32_t addr)
{
	int i = MMIOBusLookup(addr);
	if (i >= 0) __atomic_add_fetch(&regions[i].stats.backpatches, 1, __ATOMIC_RELAXED);
}

bool MMIOBusGetStats(int idx, char name_out[32], uint32_t *base, uint32_t *size,
                     MMIORegionStats *out)
{
	if (idx < 0 || idx >= n_regions) return false;
	strncpy(name_out, regions[idx].dev->name, 31); name_out[31] = 0;
	*base = regions[idx].base; *size = regions[idx].size; *out = regions[idx].stats;
	return true;
}

bool MMIOBusRegionIsActive(int idx)
{
	if (idx < 0 || idx >= n_regions) return false;
	return __atomic_load_n(&regions[idx].active, __ATOMIC_ACQUIRE) != 0;
}

void MMIOBusDumpStats(FILE *f)
{
	if (!n_regions) return;
	fprintf(f, "[MMIO] bus stats (%d regions, hull 0x%08x-0x%08x, "
	        "sparse=%d):\n", n_regions, mmio_bus_lo, mmio_bus_hi,
	        mmio_sparse_count);
	for (int i = 0; i < n_regions; i++) {
		const MMIORegionStats *s = &regions[i].stats;
		fprintf(f, "[MMIO]   %-12s 0x%08x+0x%06x reads=%llu writes=%llu "
		        "jit_faults=%llu backpatches=%llu idle_sleeps=%llu\n",
		        regions[i].dev->name, regions[i].base, regions[i].size,
		        (unsigned long long)s->reads, (unsigned long long)s->writes,
		        (unsigned long long)s->jit_faults, (unsigned long long)s->backpatches,
		        (unsigned long long)s->idle_sleeps);
	}
}
