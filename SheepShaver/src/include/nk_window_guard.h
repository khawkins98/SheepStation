/*
 *  nk_window_guard.h - #1882 NanoKernel-window write guard: pure planning and
 *  classification (NS_M18_NK_WINDOW_GUARD, DEFAULT-OFF).
 *
 *  Header-only so the emulator and the standalone machine-layer suite share one
 *  definition without new build wiring (same precedent as host_page_prot.h).
 *
 *  WHY (technical).  The NewWorld Trampoline - Apple's code, run as guest code -
 *  installs the NanoKernel body at guest-physical 0x00f10000 and then authors the
 *  LIVE bank table at IRP+0xDF0 with that region left OUT: on every retained
 *  v02.27 dump and on the QEMU mac99 oracle (9.2.2, 512 MiB) the banks are
 *  [00004000,00c00000) [00e58000,00eff000) [01000000,..) ..., i.e. a hole at
 *  [0x00eff000,0x01000000) (docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md).
 *  The NanoKernel's page list is built from those banks, so on a machine that
 *  honours it no blue logical address maps into the hole (QEMU: logical
 *  0x00f0ff40 -> physical 0x0126cf40).  Our PPC lane is flat V=P, so a blue
 *  store to logical 0x00f0ff40 lands ON the NanoKernel instead (#1882 W2,
 *  #1151 WILD-BLR).  The guest's memory map is right; our translation is not.
 *
 *  WHY (plain).  A disk read into an ordinary file buffer silently overwrote the
 *  NanoKernel's own jump table; the emulator died seconds later somewhere
 *  unrelated, or not at all.  This guard makes that store the failure: it is
 *  refused at the instruction, with the writer named, while the NanoKernel's
 *  words are still intact.
 *
 *  WHAT THIS DOES NOT DO (deliberate limits - do not widen by accident):
 *   - It is NOT the fix.  It does not translate anything, redirect anything, or
 *     move anything.  A refused store ends the run (fail-stop).
 *   - The hole is READ from the guest's live bank table at arm time; nothing
 *     here hard-codes 0x00f10000.  A table that does not bracket the published
 *     NanoKernel vector refuses to arm rather than guessing.
 *   - Only the host pages wholly inside the hole are protected (host pages are
 *     16 KiB on Apple Silicon, guest pages 4 KiB), so hole edges that share a host
 *     page with published RAM are UNGUARDED and reported as such.
 *   - The classification below trusts the JIT's native-owner lookup for "who
 *     stored".  A store it cannot attribute is RELEASED and logged, never refused:
 *     the guard refuses only what it can name.
 */
#ifndef NS_NK_WINDOW_GUARD_H
#define NS_NK_WINDOW_GUARD_H

#include <stdint.h>

enum NkWindowGuardRefusal {
	NKWG_PLAN_OK = 0,
	NKWG_PLAN_NO_BANKS,            /* live table empty: nothing to bracket with */
	NKWG_PLAN_VECTOR_OUTSIDE_RAM,  /* published NK vector is not guest RAM */
	NKWG_PLAN_VECTOR_IN_BANK,      /* the NK vector IS published RAM: no hole to guard */
	NKWG_PLAN_HOLE_TOO_LARGE,      /* > NKWG_MAX_HOLE: refuse to protect a large region */
	NKWG_PLAN_NO_WHOLE_HOST_PAGE   /* hole smaller than one aligned host page */
};

/* Upper bound on what the guard will ever protect.  4 MiB is the whole Mac OS
 * ROM image aperture (TRAMP_PARCEL_SIZE); the measured hole is ~1 MiB.  A larger
 * "hole" means the bank table is not the shape this guard was built for. */
static const uint32_t NKWG_MAX_HOLE = 0x00400000u;
static const unsigned NKWG_MAX_BANKS = 26;   /* NKSystemInfo.MaxBanks */

struct NkWindowGuardPlan {
	bool valid;
	int refusal;                 /* NkWindowGuardRefusal */
	unsigned banks_seen;         /* non-empty live banks */
	uint32_t hole_lo, hole_hi;   /* guest-physical gap holding the NK vector */
	uint32_t guard_lo, guard_hi; /* host-page-aligned interior actually protected */
};

static inline const char *NkWindowGuardRefusalName(int refusal)
{
	switch (refusal) {
	case NKWG_PLAN_OK: return "ok";
	case NKWG_PLAN_NO_BANKS: return "no-live-banks";
	case NKWG_PLAN_VECTOR_OUTSIDE_RAM: return "nk-vector-outside-ram";
	case NKWG_PLAN_VECTOR_IN_BANK: return "nk-vector-inside-a-published-bank";
	case NKWG_PLAN_HOLE_TOO_LARGE: return "hole-larger-than-4MiB";
	case NKWG_PLAN_NO_WHOLE_HOST_PAGE: return "no-whole-host-page-inside-hole";
	}
	return "unknown";
}

/* pairs = the live bank table as {start,size} words (NKSystemInfo.Bank0Start..),
 * n_pairs <= 26.  nk_vector = an address the live NanoKernel itself published
 * as code (the EXT vector at KDP+0x374), used only to pick WHICH gap is its
 * window.  host_page must be a power of two. */
static inline NkWindowGuardPlan NkWindowGuardPlanFor(const uint32_t *pairs,
                                                     unsigned n_pairs,
                                                     uint32_t nk_vector,
                                                     uint32_t ram_base,
                                                     uint32_t ram_size,
                                                     uint32_t host_page)
{
	NkWindowGuardPlan plan = {};
	plan.refusal = NKWG_PLAN_NO_BANKS;
	const uint64_t ram_end = (uint64_t)ram_base + ram_size;
	if (!pairs || host_page == 0 || (host_page & (host_page - 1)) != 0)
		return plan;
	if (n_pairs > NKWG_MAX_BANKS)
		n_pairs = NKWG_MAX_BANKS;
	/* The hole is bounded below by the highest bank END at or below the vector
	 * and above by the lowest bank START above it; RAM bounds close an open side. */
	uint64_t lo = ram_base, hi = ram_end;
	for (unsigned i = 0; i < n_pairs; ++i) {
		const uint64_t start = pairs[2 * i], size = pairs[2 * i + 1];
		if (size == 0)
			continue;
		plan.banks_seen++;
		const uint64_t end = start + size;
		if (nk_vector >= start && nk_vector < end) {
			plan.refusal = NKWG_PLAN_VECTOR_IN_BANK;
			return plan;
		}
		if (end <= nk_vector && end > lo)
			lo = end;
		if (start > nk_vector && start < hi)
			hi = start;
	}
	if (plan.banks_seen == 0) {
		plan.refusal = NKWG_PLAN_NO_BANKS;
		return plan;
	}
	if (nk_vector < ram_base || nk_vector >= ram_end) {
		plan.refusal = NKWG_PLAN_VECTOR_OUTSIDE_RAM;
		return plan;
	}
	if (hi - lo > NKWG_MAX_HOLE) {
		plan.refusal = NKWG_PLAN_HOLE_TOO_LARGE;
		return plan;
	}
	const uint64_t mask = (uint64_t)host_page - 1;
	const uint64_t glo = (lo + mask) & ~mask;
	const uint64_t ghi = hi & ~mask;
	plan.hole_lo = (uint32_t)lo;
	plan.hole_hi = (uint32_t)hi;
	if (ghi <= glo) {
		plan.refusal = NKWG_PLAN_NO_WHOLE_HOST_PAGE;
		return plan;
	}
	plan.guard_lo = (uint32_t)glo;
	plan.guard_hi = (uint32_t)ghi;
	plan.refusal = NKWG_PLAN_OK;
	plan.valid = true;
	return plan;
}

enum NkWindowGuardVerdict {
	NKWG_OUTSIDE = 0,          /* not a guarded address: not ours to handle */
	NKWG_RELEASE_OWNER,        /* JIT store from code inside the hole: the NK itself */
	NKWG_RELEASE_ARENA,        /* JIT store from the arena alias: emulator vs emulated
	                            * 68k code is not separable by PC - log, do not refuse */
	NKWG_RELEASE_UNATTRIBUTED, /* JIT store whose owner block could not be looked up */
	NKWG_RELEASE_HOST,         /* not a JIT store: host C++ or the interpreter */
	NKWG_REFUSE_FOREIGN        /* JIT store from guest code outside the hole: refuse */
};

static inline const char *NkWindowGuardVerdictName(int verdict)
{
	switch (verdict) {
	case NKWG_OUTSIDE: return "outside";
	case NKWG_RELEASE_OWNER: return "released-owner";
	case NKWG_RELEASE_ARENA: return "released-arena-ambiguous";
	case NKWG_RELEASE_UNATTRIBUTED: return "released-jit-unattributed";
	case NKWG_RELEASE_HOST: return "released-host-or-interpreter";
	case NKWG_REFUSE_FOREIGN: return "REFUSED-FOREIGN";
	}
	return "unknown";
}

/* guest_ea: the faulting guest-physical address (host address - NATMEM base).
 * arena_lo/arena_hi: the executable alias of the NK window ([0x68000000,
 * 0x68100000) on HEAVY), 0/0 when absent. */
static inline int NkWindowGuardClassify(const NkWindowGuardPlan &plan,
                                        uint32_t guest_ea,
                                        bool fault_in_jit,
                                        bool owner_known,
                                        uint32_t owner_pc,
                                        uint32_t arena_lo,
                                        uint32_t arena_hi)
{
	if (!plan.valid || guest_ea < plan.guard_lo || guest_ea >= plan.guard_hi)
		return NKWG_OUTSIDE;
	if (!fault_in_jit)
		return NKWG_RELEASE_HOST;
	if (!owner_known)
		return NKWG_RELEASE_UNATTRIBUTED;
	if (owner_pc >= plan.hole_lo && owner_pc < plan.hole_hi)
		return NKWG_RELEASE_OWNER;
	if (arena_hi > arena_lo && owner_pc >= arena_lo && owner_pc < arena_hi)
		return NKWG_RELEASE_ARENA;
	return NKWG_REFUSE_FOREIGN;
}

#endif /* NS_NK_WINDOW_GUARD_H */
