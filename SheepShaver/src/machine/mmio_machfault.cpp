/*
 *  mmio_machfault.cpp - JIT-path MMIO dispatch (MACHINE-LAYER-PLAN section 2b path 1).
 *  Runs on the Mach exception-handler thread with the CPU thread suspended (section 2g):
 *  no malloc, no foreign locks, stdio only on terminal-abort paths.
 *  Port of spikes/s2-mach-fault-decode/main.cpp (decode at :120, inject at :128-130).
 */

#include "mmio_bus.h"
#include "a64_mmio_decode.h"
// Linux still links the inert fallback below; keep Mach types out of that build
// so a portable emulator does not require headers for an unavailable fault ABI.
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/thread_status.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The real backpatcher lives in ppc-jit.cpp (Task 9), compiled only when that build
// defines NS_MMIO_BACKPATCH (rev 2 finding C4). Those are STRONG definitions that, when
// present, override the weak no-op defaults below.
//
// On Mach-O a plain `weak` (or `weak_import`) *undefined* symbol still fails to link -
// the static linker can only mark a symbol weak if some linked image defines it. So
// rather than rely on a NULL address for an absent symbol, we provide weak default
// definitions here: any build without the strong overrides (the emulator build before
// Task 9, the rom-harness build, and this standalone unit test) links these inert stubs
// and the backpatch path stays cold-only. The pointer guards in MMIOMachFaultDispatch
// remain valid (the symbols are always non-NULL; the stubs simply return false).
extern "C" __attribute__((weak)) bool ppc_jit_pc_in_cache(const void *host_pc)
{ (void)host_pc; return false; }
extern "C" __attribute__((weak)) bool ppc_jit_backpatch_mmio(uint32_t *site, const A64MemAccess *acc,
                                                             int *refusal, int *mode)
{
	(void)site; (void)acc;
	if (refusal) *refusal = MMIO_PATCH_REFUSED_UNAVAILABLE;
	if (mode) *mode = MMIO_PATCH_MODE_NONE;
	return false;
}
extern "C" __attribute__((weak)) int ppc_jit_mmio_site_owner(const void *host_pc,
	uint32_t *block_pc, uint32_t *native_off, uint32_t *src_pc, uint32_t *src_op)
{ (void)host_pc; (void)block_pc; (void)native_off; (void)src_pc; (void)src_op; return 0; }
extern "C" __attribute__((weak)) int ppc_jit_mmio_site_guest_pc(const void *host_pc,
	uint32_t *guest_pc_out)
{ (void)host_pc; if (guest_pc_out) *guest_pc_out = 0; return MMIO_SITE_PC_UNMAPPED; }
extern "C" __attribute__((weak)) uint64_t ppc_jit_mmio_code_generation(void)
{ return 0; }
extern "C" __attribute__((weak)) void ppc_jit_mmio_patch_stats(uint64_t *thunks_laid,
	uint64_t *far_patches, unsigned *sites_live, unsigned *site_capacity)
{
	if (thunks_laid) *thunks_laid = 0;
	if (far_patches) *far_patches = 0;
	if (sites_live) *sites_live = 0;
	if (site_capacity) *site_capacity = 0;
}
/* #3242 site-id receipts; mode -1 = no JIT in this binary (no line printed). */
extern "C" __attribute__((weak)) void ppc_jit_mmio_site_id_stats(int *mode,
	uint64_t *lookups, uint64_t *hits, uint64_t *misses)
{
	if (mode) *mode = -1;
	if (lookups) *lookups = 0;
	if (hits) *hits = 0;
	if (misses) *misses = 0;
}
/* #3209/#3221 multi-reason refusal receipts (all zero without the JIT). */
extern "C" __attribute__((weak)) void ppc_jit_mmio_refusal_overlap_stats(
	uint64_t *multi, uint64_t per_reason[MMIO_PATCH_REFUSED_COUNT])
{
	if (multi) *multi = 0;
	if (per_reason) memset(per_reason, 0, sizeof(uint64_t) * MMIO_PATCH_REFUSED_COUNT);
}

#define MMIO_BACKPATCH_THRESHOLD 8

/* ---- Per-site fault counters (touched ONLY by the single Mach handler thread
 * while the emulation thread is suspended -> no locking; preallocated, no malloc,
 * section 2g).
 *
 * WHAT IT PROTECTS: a native site is patched only after MMIO_BACKPATCH_THRESHOLD
 * faults.  A patched site always calls the thunk, so a site that only rarely
 * reaches device space (shared code whose base register is usually RAM) would
 * pay the thunk's C round trip on every RAM access.  The threshold keeps such
 * sites on their native load/store.  It does not prove a site is monomorphic:
 * the thunk keeps its non-MMIO raw replay and the direct-site guard for that.
 *
 * #3174 (VERIFIED in this source before the change): the pre-#3174 table was
 * 1,024 open-addressed entries keyed by native PC, probed 8 deep, NEVER cleared.
 * The code cache is bump-allocated and recompiles constantly (the 9.2.2
 * installer recompiles ~765-823k blocks and rewinds the cache ~4 times), so every
 * dead block leaves entries behind.  Once a site's 8-slot neighbourhood is full
 * the old code returned count 1 forever: that site paid a ~7 us host fault on
 * every access for the rest of the run (measured up to 8.7M ATA Data faults).
 * After a rewind, a stale entry could also hand a NEW site an old count and
 * patch it on its first fault, bypassing the threshold.
 *
 * Reach policy (default): 512 sets x 8 ways.  Each entry carries the code-cache
 * generation it was counted in (stale generations are free slots) and a
 * last-fault stamp; a full set evicts its least recently faulting entry, and a
 * successful patch frees its slot (a patched site never faults again: its word
 * is now a BL).  Dead code never faults again either, so it ages out.  A live
 * site still needs MMIO_BACKPATCH_THRESHOLD faults while resident, so the
 * threshold keeps its meaning; what is gone is "refuse forever".
 * What this does NOT establish: that a site whose count was evicted by a burst
 * of 8+ other faulting sites in the same set will be re-counted promptly (it
 * restarts from 1 -- counted as evicted= in the receipt).
 *
 * Legacy policy (NS_JIT_MMIO_PATCH_REACH=0): the pre-#3174 table verbatim, kept
 * as the rollback and as the matched control for the live comparison. */
#define LEGACY_SITE_TABLE_SIZE 1024   // power of two
static struct { uintptr_t pc; uint32_t count; } legacy_site_table[LEGACY_SITE_TABLE_SIZE];

#define SITE_SETS 512                 // power of two
#define SITE_WAYS 8
#define SITE_EVICT_HIST_WAYS 8        // per-set ring of recently evicted live-gen sites (#3209/#3221)
struct SiteCounter {
	uintptr_t pc;          // 0 = free
	uint64_t  generation;  // code-cache generation the count belongs to
	uint64_t  stamp;       // fault clock at the last fault (LRU victim choice)
	uint32_t  count;
};
struct EvictedSite {
	uintptr_t pc;
	uint64_t  generation;
};
static SiteCounter site_sets[SITE_SETS][SITE_WAYS];
static EvictedSite site_evict_hist[SITE_SETS][SITE_EVICT_HIST_WAYS];
static unsigned site_evict_hist_next[SITE_SETS];
static uint64_t site_clock;
static bool site_policy_reach = true;

enum SiteRoute {
	ROUTE_PATCHED = 0,      // this fault rewrote the site (no device access on this fault)
	ROUTE_WARMING,          // below threshold (or restarted after eviction)
	ROUTE_TABLE_FULL,       // legacy only: probe neighbourhood full, counted as 1 forever
	ROUTE_OUTSIDE_CACHE,    // faulting PC not in the JIT code cache: never patchable
	ROUTE_REFUSED_BASE      // + MMIOPatchRefusal reason
};
#define SITE_ROUTE_COUNT (ROUTE_REFUSED_BASE + MMIO_PATCH_REFUSED_COUNT)
static uint64_t site_route[SITE_ROUTE_COUNT];
static uint64_t site_evictions;              // live-generation entry displaced by LRU
static uint64_t site_recounted_after_evict;  // evicted live-gen site restarting from count 1
static uint64_t site_stale_reclaims;         // older-generation entry reused
/* #3174 raw-load patching (lwbrx/lhbrx shape, see MMIOPatchMode).  The JIT
 * enforces the policy; this side only prints it and counts the patches, which
 * are a subset of patched= (one per site, on the fault that patched it). */
static bool site_raw_load_policy = true;
static uint64_t site_raw_load_patched;

/* ---- Refusal census (NS_JIT_MMIO_REFUSAL_CENSUS=1, default off; #3174) ----
 * WHY: the exit line says how many faults each refusal reason cost, not which
 * code paid them.  Before designing a fix for a refusal bucket, name its sites:
 * native PC, the decoded access and the word after it, the guest EAs, and (via
 * the JIT hook) the owning guest block and, when NS_JIT_FATAL_MAP=1 recorded
 * the block's source intervals, the exact guest instruction.  Keyed by
 * (site, code generation, reason); the owner lookup runs once per key, on this
 * Mach thread while the emulation thread is suspended.  Bounded: faults at a
 * key that does not fit are counted in overflow_faults=, never dropped
 * silently.  Off, the fault path pays one predicted branch on refusals only. */
#define REFUSAL_CENSUS_SITES 64
struct RefusalCensusEntry {
	uintptr_t pc;
	uint64_t  generation, refusals;
	uint32_t  insn, next, ea_first, ea_last, block_pc, native_off, src_pc, src_op;
	int       reason, owner;   // owner: 0 unknown, 1 block, 2 block + source instruction
};
static RefusalCensusEntry refusal_census[REFUSAL_CENSUS_SITES];
static unsigned refusal_census_used;
static uint64_t refusal_census_overflow;
static bool refusal_census_on;

void MMIOMachFaultSetRefusalCensus(bool on)
{
	refusal_census_on = on;
	memset(refusal_census, 0, sizeof refusal_census);
	refusal_census_used = 0;
	refusal_census_overflow = 0;
}

void MMIOMachFaultSetRawLoadPolicy(bool on) { site_raw_load_policy = on; }

static void refusal_census_note(uintptr_t pc, uint32_t insn, uint32_t ea, int reason)
{
	const uint64_t gen = ppc_jit_mmio_code_generation();
	for (unsigned i = 0; i < refusal_census_used; i++) {
		RefusalCensusEntry *e = &refusal_census[i];
		if (e->pc == pc && e->generation == gen && e->reason == reason) {
			e->refusals++;
			e->ea_last = ea;
			return;
		}
	}
	if (refusal_census_used == REFUSAL_CENSUS_SITES) {
		refusal_census_overflow++;
		return;
	}
	RefusalCensusEntry *e = &refusal_census[refusal_census_used++];
	memset(e, 0, sizeof *e);
	e->pc = pc;
	e->generation = gen;
	e->refusals = 1;
	e->insn = insn;
	e->next = ((const uint32_t *)pc)[1];   // same-task read: pc is in the code cache
	e->ea_first = e->ea_last = ea;
	e->reason = reason;
	e->owner = ppc_jit_mmio_site_owner((const void *)pc, &e->block_pc, &e->native_off,
	                                   &e->src_pc, &e->src_op);
}

static const char *refusal_name(int reason)
{
	switch (reason) {
	case MMIO_PATCH_REFUSED_UNAVAILABLE:   return "unavailable";
	case MMIO_PATCH_REFUSED_NO_THUNK:      return "no_thunk";
	case MMIO_PATCH_REFUSED_REGISTRY_FULL: return "registry_full";
	case MMIO_PATCH_REFUSED_OUT_OF_RANGE:  return "out_of_range";
	case MMIO_PATCH_REFUSED_SWAP_CONTRACT: return "swap_contract";
	default:                               return "unknown";
	}
}

void MMIOMachFaultSetSitePolicy(bool reach)
{
	site_policy_reach = reach;
	memset(legacy_site_table, 0, sizeof legacy_site_table);
	memset(site_sets, 0, sizeof site_sets);
	memset(site_evict_hist, 0, sizeof site_evict_hist);
	memset(site_evict_hist_next, 0, sizeof site_evict_hist_next);
	memset(site_route, 0, sizeof site_route);
	site_clock = site_evictions = site_recounted_after_evict = site_stale_reclaims = 0;
	site_raw_load_patched = 0;
}

bool MMIOMachFaultSitePolicyReach(void) { return site_policy_reach; }

static uint32_t legacy_site_count_bump(uintptr_t pc, bool *table_full)
{
	uint32_t h = (uint32_t)(pc >> 2) & (LEGACY_SITE_TABLE_SIZE - 1);
	for (unsigned probe = 0; probe < 8; probe++, h = (h + 1) & (LEGACY_SITE_TABLE_SIZE - 1)) {
		if (legacy_site_table[h].pc == pc) return ++legacy_site_table[h].count;
		if (legacy_site_table[h].pc == 0) { legacy_site_table[h].pc = pc; legacy_site_table[h].count = 1; return 1; }
	}
	*table_full = true;
	return 1;   // table pressure: behave as cold (keep injecting)
}

/* Returns the count including this fault; *slot names the entry so a successful
 * patch can free it.  Never refuses. */
static uint32_t site_count_bump(uintptr_t pc, SiteCounter **slot)
{
	const uint64_t gen = ppc_jit_mmio_code_generation();
	// Sites are 4-byte aligned and blocks are scattered across a large cache:
	// fold a high slice in so neighbouring blocks' sites spread across sets.
	const uint32_t set = (uint32_t)((pc >> 2) ^ (pc >> 14)) & (SITE_SETS - 1);   // == MMIOMachFaultSiteSetForTest
	SiteCounter *ways = site_sets[set];
	SiteCounter *victim = NULL;
	++site_clock;
	for (unsigned w = 0; w < SITE_WAYS; w++) {
		SiteCounter *e = &ways[w];
		if (e->pc == pc && e->generation == gen) {
			e->stamp = site_clock;
			*slot = e;
			return ++e->count;
		}
		// Free and stale slots beat any live one; among live ones, oldest stamp.
		if (!victim) { victim = e; continue; }
		const bool v_live = victim->pc && victim->generation == gen;
		const bool e_live = e->pc && e->generation == gen;
		if (v_live && (!e_live || e->stamp < victim->stamp))
			victim = e;
	}
	// #3209/#3221 starvation visibility: if this live-generation site was
	// evicted from this set earlier and is now restarting from count 1, count
	// it separately from harmless dead-code eviction.
	EvictedSite *hist = site_evict_hist[set];
	for (unsigned h = 0; h < SITE_EVICT_HIST_WAYS; h++) {
		if (hist[h].pc == pc && hist[h].generation == gen) {
			site_recounted_after_evict++;
			hist[h].pc = 0;
			break;
		}
	}
	if (victim->pc) {
		if (victim->generation == gen) {
			site_evictions++;
			bool seen = false;
			for (unsigned h = 0; h < SITE_EVICT_HIST_WAYS; h++) {
				if (hist[h].pc == victim->pc && hist[h].generation == gen) {
					seen = true;
					break;
				}
			}
			if (!seen) {
				unsigned idx = site_evict_hist_next[set]++ & (SITE_EVICT_HIST_WAYS - 1);
				hist[idx].pc = victim->pc;
				hist[idx].generation = gen;
			}
		} else {
			site_stale_reclaims++;
		}
	}
	victim->pc = pc;
	victim->generation = gen;
	victim->stamp = site_clock;
	victim->count = 1;
	*slot = victim;
	return 1;
}

void MMIOMachFaultReport(FILE *f, const char *when)
{
	uint64_t total = 0;
	for (unsigned i = 0; i < SITE_ROUTE_COUNT; i++) total += site_route[i];
	uint64_t thunks = 0, far_patches = 0;
	unsigned live = 0, capacity = 0;
	ppc_jit_mmio_patch_stats(&thunks, &far_patches, &live, &capacity);
	const uint64_t *r = site_route;
	fprintf(f, "[MMIO-SITE-PATCH] when=%s policy=%s faults=%llu patched=%llu unpatched=%llu "
	        "warming=%llu table_full=%llu out_of_range=%llu registry_full=%llu "
	        "swap_contract=%llu no_thunk=%llu unavailable=%llu outside_cache=%llu "
	        "evicted=%llu recounted_after_evict=%llu stale_reclaimed=%llu thunks_laid=%llu far_patches=%llu "
	        "sites_live=%u/%u raw_load=%s raw_load_patched=%llu\n",
	        when, site_policy_reach ? "reach" : "legacy",
	        (unsigned long long)total, (unsigned long long)r[ROUTE_PATCHED],
	        (unsigned long long)(total - r[ROUTE_PATCHED]),
	        (unsigned long long)r[ROUTE_WARMING], (unsigned long long)r[ROUTE_TABLE_FULL],
	        (unsigned long long)r[ROUTE_REFUSED_BASE + MMIO_PATCH_REFUSED_OUT_OF_RANGE],
	        (unsigned long long)r[ROUTE_REFUSED_BASE + MMIO_PATCH_REFUSED_REGISTRY_FULL],
	        (unsigned long long)r[ROUTE_REFUSED_BASE + MMIO_PATCH_REFUSED_SWAP_CONTRACT],
	        (unsigned long long)r[ROUTE_REFUSED_BASE + MMIO_PATCH_REFUSED_NO_THUNK],
	        (unsigned long long)r[ROUTE_REFUSED_BASE + MMIO_PATCH_REFUSED_UNAVAILABLE],
	        (unsigned long long)r[ROUTE_OUTSIDE_CACHE],
	        (unsigned long long)site_evictions, (unsigned long long)site_recounted_after_evict,
	        (unsigned long long)site_stale_reclaims,
	        (unsigned long long)thunks, (unsigned long long)far_patches, live, capacity,
	        site_raw_load_policy ? "on" : "off", (unsigned long long)site_raw_load_patched);
	/* #3242: a line of its own so the main line's fixed tail stays byte-stable.
	 * lookups= counts thunk dispatches in both modes, so a matched off/on pair can
	 * check that both arms ran the same number of thunk calls; hits+misses ==
	 * lookups when on, both 0 when off (the search ran every time). */
	int id_mode = -1;
	uint64_t id_lookups = 0, id_hits = 0, id_misses = 0;
	ppc_jit_mmio_site_id_stats(&id_mode, &id_lookups, &id_hits, &id_misses);
	if (id_mode >= 0)
		fprintf(f, "[MMIO-SITE-ID] when=%s site_id=%s lookups=%llu hits=%llu misses=%llu\n",
		        when, id_mode ? "on" : "off", (unsigned long long)id_lookups,
		        (unsigned long long)id_hits, (unsigned long long)id_misses);
	/* #3209/#3221: emitted only when at least one refused fault matched 2+ refusal
	 * predicates simultaneously, so fixed primary precedence never silently hides
	 * a secondary bucket such as swap_contract=. */
	uint64_t refusal_multi = 0;
	uint64_t refusal_any[MMIO_PATCH_REFUSED_COUNT] = {};
	ppc_jit_mmio_refusal_overlap_stats(&refusal_multi, refusal_any);
	if (refusal_multi > 0)
		fprintf(f, "[MMIO-SITE-REFUSAL-OVERLAP] when=%s multi=%llu no_thunk=%llu "
		        "registry_full=%llu out_of_range=%llu swap_contract=%llu\n",
		        when, (unsigned long long)refusal_multi,
		        (unsigned long long)refusal_any[MMIO_PATCH_REFUSED_NO_THUNK],
		        (unsigned long long)refusal_any[MMIO_PATCH_REFUSED_REGISTRY_FULL],
		        (unsigned long long)refusal_any[MMIO_PATCH_REFUSED_OUT_OF_RANGE],
		        (unsigned long long)refusal_any[MMIO_PATCH_REFUSED_SWAP_CONTRACT]);
	if (!refusal_census_on)
		return;
	fprintf(f, "[MMIO-REFUSAL-CENSUS] when=%s sites=%u/%u overflow_faults=%llu\n", when,
	        refusal_census_used, (unsigned)REFUSAL_CENSUS_SITES,
	        (unsigned long long)refusal_census_overflow);
	for (unsigned i = 0; i < refusal_census_used; i++) {
		const RefusalCensusEntry *e = &refusal_census[i];
		A64MemAccess acc;
		const bool decoded = A64DecodeMMIOAccess(e->insn, &acc);
		fprintf(f, "[MMIO-REFUSAL-CENSUS] site=%p gen=%llu reason=%s refusals=%llu op=%s "
		        "width=%u rt=%u insn=%08x next=%08x paired_swap=%d ea_first=%08x ea_last=%08x ",
		        (void *)e->pc, (unsigned long long)e->generation, refusal_name(e->reason),
		        (unsigned long long)e->refusals,
		        decoded ? (acc.is_load ? "load" : "store") : "undecoded",
		        decoded ? 1u << acc.size_log2 : 0u, decoded ? acc.rt : 0u, e->insn, e->next,
		        decoded && A64IsPairedSwap(e->next, acc.size_log2, acc.rt) ? 1 : 0,
		        e->ea_first, e->ea_last);
		if (e->owner >= 1)
			fprintf(f, "block=%08x+0x%x ", e->block_pc, e->native_off);
		else
			fprintf(f, "block=UNMEASURED ");
		if (e->owner >= 2)
			fprintf(f, "src=%08x src_op=%08x\n", e->src_pc, e->src_op);
		else
			fprintf(f, "src=UNMEASURED(NS_JIT_FATAL_MAP=1 names it)\n");
	}
}

#ifdef MACHINE_PROFILE_STANDALONE_TEST
/* Test-only read of one route bucket (unit tests assert the receipt arithmetic). */
uint64_t MMIOMachFaultRouteCountForTest(int route) { return site_route[route]; }
uint64_t MMIOMachFaultEvictionsForTest(void) { return site_evictions; }
uint64_t MMIOMachFaultRecountedAfterEvictForTest(void) { return site_recounted_after_evict; }
uint64_t MMIOMachFaultStaleReclaimsForTest(void) { return site_stale_reclaims; }
uint64_t MMIOMachFaultRawLoadPatchedForTest(void) { return site_raw_load_patched; }
unsigned MMIOMachFaultSiteSetForTest(uintptr_t pc)
{ return (unsigned)((pc >> 2) ^ (pc >> 14)) & (SITE_SETS - 1); }
#endif

bool MMIOHostFaultGuestAddress(uintptr_t host_addr, uintptr_t live_base,
	uintptr_t physical_base, uintptr_t logical_base, uintptr_t emu_base,
	uint32_t *guest_addr)
{
	if (!guest_addr || !live_base)
		return false;
	if (live_base != physical_base &&
	    (!logical_base || live_base != logical_base) &&
	    (!emu_base || live_base != emu_base))
		return false;
	if (host_addr < live_base)
		return false;
	const uintptr_t delta = host_addr - live_base;
	if (delta > UINT32_MAX || live_base + delta != host_addr)
		return false;
	*guest_addr = (uint32_t)delta;
	return true;
}

bool MMIOMachFaultDispatch(uint32_t guest_addr, void *thread_state64)
{
#ifdef _STRUCT_ARM_THREAD_STATE64
	_STRUCT_ARM_THREAD_STATE64 *ts = (_STRUCT_ARM_THREAD_STATE64 *)thread_state64;
	if (!ts) return false;
	uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(*ts);   // PAC-safe (S2 section 3)
	if (!pc) return false;
	uint32_t insn = *(const uint32_t *)pc;                       // same-task read (S2 section 4.3)

	A64MemAccess acc;
	if (!A64DecodeMMIOAccess(insn, &acc)) {
		// In bus range but not a JIT guest-access form: a host C++ accessor or our
		// own tooling touched device space through a raw pointer. Contract violation
		// (MACHINE-LAYER-PLAN section 2b host-accessor path): abort loudly, never skip.
		fprintf(stderr, "[MMIO] FATAL: undecodable access to device addr 0x%08x at host pc %p "
		        "(insn 0x%08x) - host code must use MMIOBusRead/Write\n",
		        guest_addr, (void *)pc, insn);
		abort();
	}
	/* Ordinary generated accesses use x19; selector-56 shadow accesses use x10
	 * after the bounded interval resolver selects NATMEM_EMU.  The signal handler
	 * authenticates the decoded register's live value against a published realm.
	 * No other generated base register has that contract. */
	if (acc.rn != 19 && acc.rn != 10)
		return false;

	MMIOBusCountJITFault(guest_addr);
	unsigned bytes = 1u << acc.size_log2;

	// Hot site? Hand it to the backpatcher: the CPU thread is suspended AT this pc,
	// so rewriting the site and resuming WITHOUT inject re-executes it as a thunk
	// call.  Every fault lands in exactly one [MMIO-SITE-PATCH] route bucket, so
	// faults= equals the regions' jit_faults sum and unpatched= is the cost.
	if (ppc_jit_pc_in_cache((const void *)pc)) {
		bool table_full = false;
		SiteCounter *slot = NULL;
		const uint32_t count = site_policy_reach ? site_count_bump(pc, &slot)
		                                         : legacy_site_count_bump(pc, &table_full);
		if (count >= MMIO_BACKPATCH_THRESHOLD) {
			int refusal = MMIO_PATCH_REFUSED_UNAVAILABLE;
			int mode = MMIO_PATCH_MODE_NONE;
			if (ppc_jit_backpatch_mmio((uint32_t *)pc, &acc, &refusal, &mode)) {
				// The site word is now a BL: it cannot fault again at this
				// address in this generation, so its counter slot is free.
				if (slot) slot->pc = 0;
				site_route[ROUTE_PATCHED]++;
				if (mode == MMIO_PATCH_MODE_RAW_LOAD)
					site_raw_load_patched++;
				MMIOBusCountBackpatch(guest_addr);
				return true;   // state untouched; resume re-executes the patched BL
			}
			if (refusal <= MMIO_PATCH_REFUSED_NONE || refusal >= MMIO_PATCH_REFUSED_COUNT)
				refusal = MMIO_PATCH_REFUSED_UNAVAILABLE;
			site_route[ROUTE_REFUSED_BASE + refusal]++;
			if (refusal_census_on)
				refusal_census_note(pc, insn, guest_addr, refusal);
		} else {
			site_route[table_full ? ROUTE_TABLE_FULL : ROUTE_WARMING]++;
		}
	} else {
		site_route[ROUTE_OUTSIDE_CACHE]++;
	}

	// Cold path: emulate the access, skip the LDR/STR only (the REV still runs - S2 section 2 contract).
	{
		uint32_t access_pc = 0;
		const int pc_status = ppc_jit_mmio_site_guest_pc((const void *)pc, &access_pc);
		const char *access_kind = (pc_status == MMIO_SITE_PC_EXACT) ? "fault"
		                        : (pc_status == MMIO_SITE_PC_AMBIGUOUS) ? "ambiguous"
		                        : "unmapped";
		MMIOAccessPCScope pc_scope(pc_status == MMIO_SITE_PC_EXACT ? access_pc : 0u,
		                           access_kind);
		if (acc.is_load) {
			uint64_t arch = MMIOBusRead(guest_addr, bytes);
			uint64_t raw = A64SwapForWidth(arch, acc.size_log2);   // inject RAW BE; REV swaps it back
			if (acc.rt != 31)                                       // rt==31 is WZR/XZR (S2 section 4.3)
				ts->__x[acc.rt] = raw;                              // zero-extended 64-bit write
		} else {
			// Store: the JIT's REV ran BEFORE the faulting STR, so x[rt] already holds raw BE.
			uint64_t raw = (acc.rt == 31) ? 0 : ts->__x[acc.rt];
			uint64_t arch = A64SwapForWidth(raw, acc.size_log2);
			MMIOBusWrite(guest_addr, bytes, arch);
		}
	}
	arm_thread_state64_set_pc_fptr(*ts, (void *)(pc + 4));     // PAC-safe PC advance
	return true;
#else
	(void)guest_addr; (void)thread_state64;
	return false;
#endif
}
