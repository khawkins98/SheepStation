/*
 *  mmio_bus.h - Machine Layer M1 MMIO bus (MACHINE-LAYER-PLAN.md §2b)
 *
 *  Registry of guest physical address ranges -> device handlers.
 *  Three dispatch paths land here: JIT Mach-fault decode (mmio_machfault.cpp),
 *  interpreter range check (vm.hpp), explicit host accessors (MMIOBusRead/Write).
 *  Values at this API are ARCHITECTURAL (what the PPC load yields after its REV);
 *  the JIT fault path byte-swaps to/from raw BE at the injection layer.
 */

#ifndef MMIO_BUS_H
#define MMIO_BUS_H

#include <stdint.h>
#include <stdio.h>
#include "mmio_access_pc.h"

enum MMIORegionKind {
	MMIO_TRAPPED        = 0, // unmapped device registers in the legacy trap hull
	MMIO_APERTURE       = 1, // direct memory; separate registry, never trapped
	MMIO_TRAPPED_SPARSE = 2  // trapped range outside the legacy hull
};

// Lock-acquisition rank for MMIO regions. When multiple region locks are
// nested on a thread, rank must strictly increase:
//   ALIAS (10) < DBDMA/VIA (20) < ATA/GPIO/DEVICE (30) < OPENPIC (40)
// Checking DBDMA < ATA < OPENPIC and VIA < GPIO < OPENPIC finds a possible
// deadlock at the first inverted nesting edge. Only diagnostics builds
// (NS_ENABLE_DIAGNOSTICS=1, the default) check, and they abort there. Release
// builds (=0) compile the check out because it cost every access (#275), so a
// bad edge can hang there without a trace: reproduce it in a diagnostics build.
enum MMIORegionLockRank {
	MMIO_LOCK_RANK_UNRANKED = 0,
	MMIO_LOCK_RANK_ALIAS    = 10,
	MMIO_LOCK_RANK_DBDMA    = 20,
	MMIO_LOCK_RANK_VIA      = 20,
	MMIO_LOCK_RANK_ATA      = 30,
	MMIO_LOCK_RANK_GPIO     = 30,
	MMIO_LOCK_RANK_DEVICE   = 30,
	MMIO_LOCK_RANK_OPENPIC  = 40
};

struct MMIODevice {
	const char *name;
	void *opaque;
	// size in bytes: 1,2,4,8. addr is the absolute guest address.
	uint64_t (*read)(void *opaque, uint32_t addr, unsigned size);
	void (*write)(void *opaque, uint32_t addr, unsigned size, uint64_t value);
	// Optional idle hint: return true if this read found "no work" (e.g. SCC RR0 bit0==0).
	// NULL = never idle. Bus sleeps briefly after MMIO_IDLE_THRESHOLD consecutive idles.
	bool (*read_is_idle)(void *opaque, uint32_t addr, uint64_t value);
};

/* A bus-level alias, used when firmware translates one device resource into a
 * second CPU-visible window. The alias callback deliberately re-enters the bus
 * at target_base so the target region's lock remains the sole lock protecting
 * device state. Keep aliases acyclic: target_base must resolve to a different,
 * non-alias region, and no target callback may call back into the alias. Bus
 * telemetry records both the translated alias cycle and its target dispatch;
 * the device model itself still observes exactly one access. */
struct MMIOAliasDevice {
	uint32_t alias_base;
	uint32_t target_base;
	uint32_t size;
};

extern uint64_t MMIOAliasRead(void *opaque, uint32_t addr, unsigned size);
extern void MMIOAliasWrite(void *opaque, uint32_t addr, unsigned size,
	uint64_t value);

// The v02.28 machine already uses 16 regions (3 sparse); native NVRAM
// needs a seventeenth. Keep bounded headroom for optional devices.
#define MMIO_MAX_REGIONS    32
#define MMIO_MAX_APERTURES   8
#define MMIO_MAX_SPARSE      4
#define MMIO_IDLE_THRESHOLD 256
#define MMIO_IDLE_SLEEP_US  200

// #1981 NS_GUEST_CLOCK=cpu: replaces the idle-poll usleep(MMIO_IDLE_SLEEP_US) when set, so
// the paced clock can note the sleep as guest idle (the guest is polling a device register;
// without the note, the sleep burns no CPU and guest time would crawl while it waits).
// Set once at init before any device access; NULL (the default) keeps the plain usleep.
typedef void (*MMIOBusIdleSleepFn)(unsigned usec);
extern void MMIOBusSetIdleSleep(MMIOBusIdleSleepFn fn);

// Registration (init-time only, single-threaded). Overlap with an existing region
// is allowed only if fully contained (most-specific wins); else returns false.
extern bool MMIOBusRegister(uint32_t base, uint32_t size, MMIORegionKind kind,
                            const MMIODevice *dev);
extern bool MMIOBusRegisterRanked(uint32_t base, uint32_t size,
                                  MMIORegionKind kind, const MMIODevice *dev,
                                  MMIORegionLockRank rank);
extern MMIORegionLockRank MMIOBusRegionRank(int region_index);

// Pre-reserve a toggleable sparse region at cold single-threaded startup
// before MMIOBusActivate(). Starts disarmed (active=0, empty sparse interval
// [base, base)); returns slot index >= 0 or -1 on error.
extern int MMIOBusReserveSparse(uint32_t base, uint32_t size, const MMIODevice *dev);

// Arm/disarm a reserved sparse slot under its region lock so any in-flight
// handler completes before disarm returns.
extern bool MMIOBusSetReservedActive(int slot, bool active, void *opaque);

// Teardown/test reset (CPU stopped, all callers fenced). Clears all regions,
// apertures, hulls, and reserved slot state and advances MMIOBusResetEpoch().
extern void MMIOBusReset(void);
extern uint64_t MMIOBusResetEpoch(void);

// Teardown only: CPU stopped, all device callers fenced, no subsequent guest
// resume without code-cache invalidation. LIFO removal avoids moving mutexes or
// invalidating unrelated region identities. False preserves the registration.
extern bool MMIOBusUnregisterLast(const MMIODevice *dev);

// Activation gate. False by default; set by MMIOBusActivate() exactly once at startup.
// Hot paths read mmio_bus_active first (predicted-untaken branch on paravirtual).
extern bool mmio_bus_active;
extern uint32_t mmio_bus_lo, mmio_bus_hi;   // [lo, hi) hull of all regions
extern uint32_t mmio_sparse_lo[MMIO_MAX_SPARSE];
extern uint32_t mmio_sparse_hi[MMIO_MAX_SPARSE];
extern int mmio_sparse_count;
// #3242: fast-out lower bound for spans provably below every registered MMIO
// region and aperture when NS_MMIO_SPAN_HULL=1 and NS_MMIO_SPAN_CENSUS=0.
// Zero before lazy init, when hull is off, or when census is armed, so those
// paths always enter the full out-of-line helpers.
extern uint64_t mmio_fast_clear_lo;
static inline bool MMIOBusSpanFastClear(uint32_t addr, unsigned size)
{
	return size > 0 && size <= 32 && (uint64_t)addr + size <= mmio_fast_clear_lo;
}
extern void MMIOBusActivate(void);

static inline bool MMIOBusInRange(uint32_t addr)
{
	if (addr - mmio_bus_lo < mmio_bus_hi - mmio_bus_lo)
		return true;
	const int sc = __atomic_load_n(&mmio_sparse_count, __ATOMIC_ACQUIRE);
	for (int i = 0; i < sc; i++) {
		const uint32_t lo = mmio_sparse_lo[i];
		const uint32_t hi = __atomic_load_n(&mmio_sparse_hi[i], __ATOMIC_ACQUIRE);
		if (addr - lo < hi - lo)
			return true;
	}
	return false;
}

// Dispatch. Unregistered address inside the hull -> loud abort (PC-less variant;
// callers with a guest PC should log it first). Takes the owning region's lock.
extern uint64_t MMIOBusRead(uint32_t addr, unsigned size);
extern void MMIOBusWrite(uint32_t addr, unsigned size, uint64_t value);

// Dispatch through a region index previously returned by MMIOBusLookup for this
// exact address. Pair it with the registry generation: a later, more-specific
// registration can change the owner without changing the old index. These
// preserve the ordinary lock/handler/stats/trace/idle path; a stale/invalid token
// or out-of-range address falls back to the normal lookup. This guards sequential
// registry changes; MMIOBusRegister itself is not a concurrent-dispatch API.
extern uint64_t g_mmio_bus_registry_generation;
extern uint64_t MMIOBusRegistryGeneration(void);
static inline uint64_t MMIOBusRegistryGenerationFast(void)
{
	return __atomic_load_n(&g_mmio_bus_registry_generation, __ATOMIC_ACQUIRE);
}
extern uint64_t MMIOBusReadResolved(int region_index, uint64_t generation,
                                    uint32_t addr, unsigned size);
extern void MMIOBusWriteResolved(int region_index, uint64_t generation,
                                 uint32_t addr, unsigned size, uint64_t value);

enum MMIOBusSpanClass {
	MMIO_SPAN_ABSENT = 0,
	MMIO_SPAN_RESOLVED = 1,
	MMIO_SPAN_INVALID = 2
};

/* A fail-closed endpoint token for callers that have already translated an
 * Effective address.  Unlike the compatibility Resolved functions above,
 * these APIs never fall back to a fresh lookup: a stale or fabricated token is
 * an ordinary false result.  That distinction matters to the canonical MMU
 * transaction, where silently selecting a different device after permission
 * and PTE revalidation would turn evidence for one access into authority for
 * another.  Tokens contain guest coordinates only, never host pointers. */
class MMIOResolvedSpan {
public:
	MMIOResolvedSpan()
		: region_index_(-1), generation_(0), addr_(0), size_(0) {}
	int region_index() const { return region_index_; }
	uint64_t generation() const { return generation_; }
	uint32_t addr() const { return addr_; }
	unsigned size() const { return size_; }

private:
	MMIOResolvedSpan(int region_index, uint64_t generation,
	                 uint32_t addr, unsigned size)
		: region_index_(region_index), generation_(generation),
		  addr_(addr), size_(size) {}
	friend bool MMIOBusResolveSpan(uint32_t, unsigned, MMIOResolvedSpan *);
	friend MMIOBusSpanClass MMIOBusClassifySpan(uint32_t, unsigned, MMIOResolvedSpan *);
	friend bool MMIOBusReadResolvedStrict(const MMIOResolvedSpan *, uint64_t *);
	friend bool MMIOBusWriteResolvedStrict(const MMIOResolvedSpan *, uint64_t);
	friend bool MMIOBusResolvedSpanCurrent(const MMIOResolvedSpan *);
	int region_index_;
	uint64_t generation_;
	uint32_t addr_;
	unsigned size_;
};
/* Classify the complete architectural span. ABSENT means no byte belongs to a
 * modeled device; RESOLVED means every byte has the same most-specific owner;
 * holes, mixed owners, invalid widths, and wrapping spans are INVALID. */
extern MMIOBusSpanClass MMIOBusClassifySpan(uint32_t addr, unsigned size,
	                                         MMIOResolvedSpan *out);
extern bool MMIOBusResolveSpan(uint32_t addr, unsigned size,
                               MMIOResolvedSpan *out);
extern bool MMIOBusReadResolvedStrict(const MMIOResolvedSpan *span,
                                      uint64_t *out_value);
extern bool MMIOBusWriteResolvedStrict(const MMIOResolvedSpan *span,
                                       uint64_t value);
extern bool MMIOBusResolvedSpanCurrent(const MMIOResolvedSpan *span);

// Out-of-line abort helper for cpu_emulation.h's Mac2HostAddr device-space guard.
extern void mmio_mac2host_abort(uint32_t addr);

// Lookup without dispatch (for tests and for the fault path's "is this ours" check).
// Returns region index or -1.
extern int MMIOBusLookup(uint32_t addr);

/* Span-at-a-time forms of the two per-byte ownership sweeps (#1151 AY). These
 * are ownership queries only -- no device is touched, so they carry none of the
 * ordering obligations of MMIOBusRead/Write. Both answer "does any modeled
 * region / aperture intersect [addr, addr+size)?" in one pass over the registry
 * instead of one pass per byte. Semantics are identical to the per-byte loops
 * they replace; see the derivation in mmio_bus.cpp. */
extern bool MMIOBusSpanIntersects(uint32_t addr, unsigned size);
extern bool MMIOApertureSpanInRange(uint32_t addr, unsigned size);

/* #1621 B-prime P1: true iff EVERY byte of [addr, addr+size) lies in some aperture, or (while
 * mmio_bus_active) in some modeled region.  So for any sub-span of it, MMIOApertureSpanInRange
 * || (mmio_bus_active && MMIOBusSpanIntersects) is true: the XLATE JIT miss path uses this to
 * cache "keep the existing route" for a whole page exactly.  Ownership query only. */
extern bool MMIOSpanFullyClaimed(uint32_t addr, unsigned size);
/* Called (if set) after any change to the aperture/region membership or to mmio_bus_active,
 * on the thread that made it.  A consumer must only latch a flag here. */
extern void (*mmio_registry_change_hook)(void);

/* Differential-test entry points: same query, the two implementations, so the
 * unit suite can prove them pointwise equal independently of the env gate. */
extern int mmio_span_uniform_owner_fast_for_test(uint32_t addr, unsigned size);
extern int mmio_span_uniform_owner_legacy_for_test(uint32_t addr, unsigned size);

/* Hull early-out (#1151 BA), gate NS_MMIO_SPAN_HULL: NewWorld-default-ON since
 * the four-gate #1151 graduation (I1151-GATES-COMBINED.md); `=0` opts out.
 * A span provably outside
 * the union bounding box of every registered region/aperture is answered
 * without a scan. Test hook forces the mode independently of the env gate. */
extern void mmio_span_hull_set_for_test(int on);
/* Span census (#1151 BA), gate NS_MMIO_SPAN_CENSUS=1: call/verdict counters,
 * dumped at exit as [MMIO-CENSUS]. Snapshot order:
 *  0 owner_calls 1 owner_absent 2 owner_mixed 3 owner_resolved 4 owner_hull_out
 *  5 inter_calls 6 inter_true 7 inter_hull_out
 *  8 ap_calls 9 ap_true 10 ap_hull_out
 * 11 classify_calls 12 current_calls 13 resolve_calls */
extern void mmio_span_census_snapshot_for_test(uint64_t *out, int n);
extern void mmio_span_census_set_for_test(int on);

// Run fn(opaque) while holding the lock of the region owning addr (M2: scheduler
// callbacks mutating device state - MACHINE-LAYER-PLAN §2g rule 1). Returns false
// (fn not called) if no region owns addr. Lock-order rule: fn may take the
// scheduler queue mutex (device -> queue), never the reverse.
extern bool MMIOBusWithRegion(uint32_t addr, void (*fn)(void *), void *opaque);
// A capture-only observer may pin an exact region lock during serialized cold
// registration, before frontend publication. The owner must keep this region
// registered until all observers detach. Unrelated append/remove-last is safe:
// polling uses only the pinned lock, never registry count/entries or generation.
// This is not a device-address resolution token and never falls back to lookup.
class MMIOPinnedRegionLock {
public:
	MMIOPinnedRegionLock() : lock_(NULL), region_(NULL), rank_(MMIO_LOCK_RANK_UNRANKED) {}
private:
	void *lock_;
	const void *region_;
	MMIORegionLockRank rank_;
	friend bool MMIOBusPinRegionLock(uint32_t, uint32_t, MMIOPinnedRegionLock *);
	friend bool MMIOBusTryPinnedRegion(const MMIOPinnedRegionLock &, void (*)(void *), void *);
};
extern bool MMIOBusPinRegionLock(uint32_t base, uint32_t size, MMIOPinnedRegionLock *out);
// Refuses absent/busy pins without invoking fn. Callback: short, no I/O/nested
// locks. The frontend must never block behind CPU/DMA ownership of this lock.
extern bool MMIOBusTryPinnedRegion(const MMIOPinnedRegionLock &pin,
                                  void (*fn)(void *), void *opaque);

// Telemetry: per-region atomic counters.
struct MMIORegionStats {
	uint64_t reads, writes, jit_faults, backpatches, idle_sleeps;
};
extern bool MMIOBusGetStats(int region_index, char name_out[32], uint32_t *base,
                            uint32_t *size, MMIORegionStats *out);
extern bool MMIOBusRegionIsActive(int region_index);
extern void MMIOBusDumpStats(FILE *f);
// Fault-path bookkeeping (called by mmio_machfault.cpp):
extern void MMIOBusCountJITFault(uint32_t addr);
extern void MMIOBusCountBackpatch(uint32_t addr);

// Aperture registry (MMIO_APERTURE regions): separate from the trap hull.
// MMIOBusRegister with kind=MMIO_APERTURE records the entry here without extending
// mmio_bus_lo/hi or adding to the dispatch table.
extern bool MMIOApertureInRange(uint32_t addr);

/* Host-backing attestation for a registered aperture (#1620 T8).
 *
 * WHY: MMIO_APERTURE only says "never trapped"; it does NOT say the guest range
 * is mapped host memory.  NS_M11_FB_LOUD registers the framebuffer aperture while
 * leaving it unmapped, and the ATI R100 arm registers a BAR larger than its
 * populated VRAM.  A consumer that wants to read/write aperture bytes directly
 * (the canonical DR=1 data transaction under NS_M18_DATA_TXN_HOST_APERTURE)
 * must therefore be told, by the code that performed the mapping, which bytes
 * are real host memory and where they live.
 *
 * MMIOApertureSetHostBacking: the mapper attests [base, base+size) -> host_base.
 * The range must lie wholly inside ONE registered aperture, must not intersect
 * any trapped region, and may be set once per aperture; otherwise false.
 * MMIOApertureHostSpan: true iff [addr, addr+size) lies wholly inside one
 * attested range; *out_host is the host byte for addr, *out_index the aperture
 * index.  It does not check the trap registry -- callers keep their own
 * trapped-MMIO-first ordering. */
extern bool MMIOApertureSetHostBacking(uint32_t base, uint32_t size,
                                       uint8_t *host_base);
extern bool MMIOApertureHostSpan(uint32_t addr, unsigned size,
                                 uint8_t **out_host, int *out_index);

#ifdef MACHINE_PROFILE_STANDALONE_TEST
/* Test-only fault injection for a later host-aperture resolution. The
 * composite-write regression uses it to prove that a failure after every byte
 * has prepared is rejected before PTE R/C publication. `successful_calls`
 * host-span resolutions succeed, then every later call fails until the next
 * setter call. */
extern void MMIOApertureHostSpanFailAfterForTest(unsigned successful_calls);
extern unsigned MMIOApertureHostSpanCallsForTest(void);
#endif

// Mach-fault dispatch entry (implemented in mmio_machfault.cpp; declared here so
// sheepshaver_glue.cpp needs only this header). regs = ARM_THREAD_STATE64 __x base,
// pc accessors handled inside. Returns true if the access was serviced and the
// thread state was modified in place.
extern bool MMIOMachFaultDispatch(uint32_t guest_addr, void *thread_state64);

/* #3174 hot-site counting policy.  reach=true (the default) keys every fault
 * count by code-cache generation and evicts the least recently faulting entry
 * when a set is full, so stale native addresses cannot block a live site from
 * reaching the backpatch threshold.  reach=false restores the pre-#3174 table
 * (1,024 entries, never cleared, refuse-when-full) as a rollback/control.
 * Call before guest execution (it resets the counting state). */
extern void MMIOMachFaultSetSitePolicy(bool reach);
extern bool MMIOMachFaultSitePolicyReach(void);
/* #3174 raw-load patching policy (NS_JIT_MMIO_PATCH_RAW_LOAD), printed on the
 * exit line; the JIT enforces it.  Does not reset counters. */
extern void MMIOMachFaultSetRawLoadPolicy(bool on);
/* #3174 refusal census (NS_JIT_MMIO_REFUSAL_CENSUS=1): per refused site, printed
 * after the exit line as [MMIO-REFUSAL-CENSUS].  Call before guest execution. */
extern void MMIOMachFaultSetRefusalCensus(bool on);
/* One [MMIO-SITE-PATCH] exit line: every JIT fault, bucketed by what happened. */
extern void MMIOMachFaultReport(FILE *f, const char *when);

/* Authenticate a JIT host fault against the live per-block guest-memory base.
 * The three phys-zero views are deliberately congruent modulo 2^32, so merely
 * truncating host_addr - VMBaseDiff can turn a clobbered host pointer into a
 * plausible device EA.  Accept only a base the runtime actually published. */
extern bool MMIOHostFaultGuestAddress(uintptr_t host_addr, uintptr_t live_base,
	uintptr_t physical_base, uintptr_t logical_base, uintptr_t emu_base,
	uint32_t *guest_addr);

#endif
