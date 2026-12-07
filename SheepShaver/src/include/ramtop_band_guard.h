/*
 *  ramtop_band_guard.h - #2011 ram_top band writer census: pure planning,
 *  classification and bookkeeping (NS_M18_RAMTOP_BAND_GUARD, DEFAULT-OFF).
 *
 *  Header-only so the emulator and the standalone tool fixture
 *  (tools/ramtop-band-guard-test.cpp) share one definition (same precedent as
 *  nk_window_guard.h and fmc_lanes_core.h).
 *
 *  WHY (technical).  #2011 decoded four VM-on exit dumps in which a disk-cache
 *  block at a guest LOGICAL address in [RAMSize-4MiB, HTABORG) - the ram_top
 *  band, 0x0fc00000..0x0fe00000 at 256 MiB - holds its sector bytes in the
 *  FLAT host frame (NATMEM + logical EA), while the guest's own PTE maps that
 *  page to 0x07e2xxxx and the bytes there are zero.  No exit PTE maps any PA
 *  inside the band.  So some lane served a guest store to a band address as
 *  logical == physical.  The #1621 S0 census names the lane PAIR that splits
 *  these pages (ijit-natmem flat vs interp-xlate) but counts pages, not
 *  stores, so it cannot say which access WROTE the bytes.  This guard
 *  write-protects the band's host pages after the VM shadow is published and
 *  logs the first write to each host page (per re-arm period) with the lane,
 *  guest PC and EA, then releases the page so the write lands unchanged.
 *
 *  WHY (plain).  A font glyph was read from disk into a cache buffer in this
 *  band; the bytes went to the wrong host memory and the guest read zeros, the
 *  TrueType scaler then filled 7.9 MB with 0x09 and a later routine crashed on
 *  the garbage.  This instrument names the code that put the bytes in the wrong
 *  place.  It changes no bytes and no routes.
 *
 *  WHAT THIS DOES NOT DO (deliberate limits - do not widen by accident):
 *   - It is NOT a fix and NOT a refusal: every trapped write is released and
 *     retried unchanged.  The guest outcome is expected to be unchanged except
 *     for timing (each trapped page costs one host fault per re-arm period).
 *   - It observes only stores that go through the two host views it protects
 *     (NATMEM = VMBaseDiff + EA, and the NATMEM_EMU alias when present).  A
 *     store that reaches the band through any other host mapping is UNOBSERVED.
 *     A store that the interpreter translates to its real PA (0x07e2xxxx) is
 *     outside the band and correctly not trapped.
 *   - Stores before arming (the VM shadow publish) are UNOBSERVED.
 *   - The band's upper edge is the live HTAB origin: the NanoKernel's HTAB is
 *     never protected.  The NK's own real-mode (DR=0) structures inside the band
 *     (KDP at HTABORG-0x2000, the flat page list) ARE protected; their writes
 *     are logged with dr=0 and are expected, not a misserve.  DR is the CPU
 *     struct's MSR at fault time, stale inside a JIT block only if the block
 *     changes MSR (none of the scalar-store forms do).
 *   - Lane attribution: IJIT_NATMEM requires the canonical scalar realm's last
 *     resolution (instruction PC, EA, width, write, NATMEM_DIRECT verdict) to
 *     cover the faulting EA; JIT_BLOCK trusts the JIT's native-owner lookup; a
 *     fault outside the JIT cache is HOST (interpreter or host C++, including
 *     HLE and device models) and is named by the CPU struct's PC and the host
 *     symbol, which cannot tell an interpreted guest store from our own C++.
 */
#ifndef NS_RAMTOP_BAND_GUARD_H
#define NS_RAMTOP_BAND_GUARD_H

#include <stdint.h>

enum RtbRefusal {
	RTB_PLAN_OK = 0,
	RTB_PLAN_NO_RAM,          /* RAM size smaller than the 4 MiB band */
	RTB_PLAN_HTAB_OUTSIDE,    /* HTAB origin not inside (band_lo, RAM end] */
	RTB_PLAN_BAD_HOST_PAGE,   /* host page not a power of two in [4 KiB, 64 KiB] */
	RTB_PLAN_UNALIGNED,       /* band edges not host-page aligned */
	RTB_PLAN_TOO_LARGE,       /* more host pages than the bookkeeping holds */
	RTB_PLAN_NO_PROBE_ROOM,   /* band too small to hold the positive-control probe */
	RTB_PLAN_EMPTY_RANGE,     /* RtbPlanForRange: hi <= lo */
	RTB_PLAN_PROBE_OUTSIDE    /* RtbPlanForRange: probe word not inside [lo,hi), or unaligned */
};

/* The band is RAMSize - 4 MiB up to the HTAB: the same floor constant as
 * NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0 (ppc-execute.cpp ns_apr_floor), so the
 * guard watches exactly the numeric band that reroute covers for arena PCs. */
static const uint32_t RTB_BAND_BYTES = 0x00400000u;
/* The in-band positive control: 0x0fcff000 at 256 MiB (issue #2011 step 2). */
static const uint32_t RTB_PROBE_OFFSET = 0x000ff000u;
/* Bookkeeping bound: 16 KiB host pages (Apple Silicon) need at most 256 for a
 * 4 MiB band; 4 KiB host pages admit a band of at most 2 MiB (512 pages). */
static const unsigned RTB_MAX_PAGES = 512;

struct RtbPlan {
	bool valid;
	int refusal;
	uint32_t lo, hi;        /* guarded guest range [lo,hi), host-page aligned */
	uint32_t host_page;
	uint32_t probe_ea;      /* positive-control EA, inside [lo,hi) */
	unsigned pages;         /* (hi-lo)/host_page */
};

static inline bool RtbIsPow2(uint32_t v) { return v != 0 && (v & (v - 1u)) == 0; }

static inline RtbPlan RtbPlanFor(uint32_t ram_base, uint32_t ram_size,
                                 uint32_t htab_org, uint32_t host_page)
{
	RtbPlan p = {};
	p.host_page = host_page;
	if (ram_size < RTB_BAND_BYTES) { p.refusal = RTB_PLAN_NO_RAM; return p; }
	if (!RtbIsPow2(host_page) || host_page < 0x1000u || host_page > 0x10000u) {
		p.refusal = RTB_PLAN_BAD_HOST_PAGE; return p;
	}
	const uint64_t ram_end = (uint64_t)ram_base + ram_size;
	const uint32_t lo = (uint32_t)(ram_end - RTB_BAND_BYTES);
	/* The HTAB must sit strictly above the band floor and no higher than RAM
	 * end, or the geometry is not the one this guard was measured on. */
	if (htab_org <= lo || (uint64_t)htab_org > ram_end) {
		p.refusal = RTB_PLAN_HTAB_OUTSIDE; return p;
	}
	if ((lo & (host_page - 1u)) != 0 || (htab_org & (host_page - 1u)) != 0) {
		p.refusal = RTB_PLAN_UNALIGNED; return p;
	}
	const unsigned pages = (unsigned)((htab_org - lo) / host_page);
	if (pages > RTB_MAX_PAGES) { p.refusal = RTB_PLAN_TOO_LARGE; return p; }
	if (lo + RTB_PROBE_OFFSET >= htab_org) { p.refusal = RTB_PLAN_NO_PROBE_ROOM; return p; }
	p.lo = lo;
	p.hi = htab_org;
	p.pages = pages;
	p.probe_ea = lo + RTB_PROBE_OFFSET;
	p.valid = true;
	p.refusal = RTB_PLAN_OK;
	return p;
}

/* #2596 NS_M18_GAP2_WRITE_WATCH: the same trap machinery over an arbitrary
 * guest range (the NK bank table's second gap, [0x01181000,0x01184000) on the
 * measured 256 MiB arm).  The guarded range is the range widened OUTWARD to
 * whole host pages, because mprotect works on host pages: at 16 KiB that is
 * [0x01180000,0x01184000), so the 4 KiB below the gap (blue's bank-2 tail) is
 * trapped too.  The caller labels each trap in or out of the unwidened range;
 * this planner only promises the widening is outward, never inward (an inward
 * round would leave the gap's first or last bytes unwatched and read as "no
 * write").  The probe must sit inside the unwidened range, so the positive
 * control proves the fault path on a gap byte and not on a neighbour's. */
static inline RtbPlan RtbPlanForRange(uint32_t lo, uint32_t hi, uint32_t host_page,
                                      uint32_t probe_ea)
{
	RtbPlan p = {};
	p.host_page = host_page;
	if (hi <= lo) { p.refusal = RTB_PLAN_EMPTY_RANGE; return p; }
	if (!RtbIsPow2(host_page) || host_page < 0x1000u || host_page > 0x10000u) {
		p.refusal = RTB_PLAN_BAD_HOST_PAGE; return p;
	}
	const uint32_t glo = lo & ~(host_page - 1u);
	const uint64_t ghi64 = ((uint64_t)hi + host_page - 1u) & ~(uint64_t)(host_page - 1u);
	if (ghi64 > 0xffffffffull) { p.refusal = RTB_PLAN_TOO_LARGE; return p; }
	const uint32_t ghi = (uint32_t)ghi64;
	const unsigned pages = (unsigned)((ghi - glo) / host_page);
	if (pages > RTB_MAX_PAGES) { p.refusal = RTB_PLAN_TOO_LARGE; return p; }
	if (probe_ea < lo || probe_ea > hi - 4u || (probe_ea & 3u) != 0) {
		p.refusal = RTB_PLAN_PROBE_OUTSIDE; return p;
	}
	p.lo = glo;
	p.hi = ghi;
	p.pages = pages;
	p.probe_ea = probe_ea;
	p.valid = true;
	p.refusal = RTB_PLAN_OK;
	return p;
}

static inline const char *RtbRefusalName(int r)
{
	switch (r) {
	case RTB_PLAN_OK: return "ok";
	case RTB_PLAN_EMPTY_RANGE: return "empty-range";
	case RTB_PLAN_PROBE_OUTSIDE: return "probe-outside-range";
	case RTB_PLAN_NO_RAM: return "ram-smaller-than-band";
	case RTB_PLAN_HTAB_OUTSIDE: return "htab-origin-outside-band";
	case RTB_PLAN_BAD_HOST_PAGE: return "bad-host-page";
	case RTB_PLAN_UNALIGNED: return "band-not-host-page-aligned";
	case RTB_PLAN_TOO_LARGE: return "band-too-large";
	case RTB_PLAN_NO_PROBE_ROOM: return "band-too-small-for-probe";
	}
	return "unknown";
}

enum RtbLane {
	RTB_LANE_SELFTEST = 0,   /* our own arm-time probe store */
	RTB_LANE_IJIT_NATMEM,    /* canonical ijit scalar store, realm verdict NATMEM_DIRECT */
	RTB_LANE_JIT_BLOCK,      /* JIT-cache store with a native owner (legacy JIT / other emitted) */
	RTB_LANE_JIT_UNKNOWN,    /* JIT-cache store, owner not attributable */
	RTB_LANE_HOST,           /* outside the JIT cache: interpreter or host C++ */
	RTB_LANES
};

static inline const char *RtbLaneName(int l)
{
	static const char *const n[RTB_LANES] = {
		"selftest", "ijit-natmem", "jit-block", "jit-unknown", "host" };
	return (l >= 0 && l < RTB_LANES) ? n[l] : "?";
}

/* The canonical scalar realm's last resolution, written by the resolver just
 * before the emitted access runs (ppc-jit.cpp), read by the fault handler on
 * the same CPU thread. */
struct RtbRealmSnap {
	uint32_t pc, ea, width, write, kind;
};
static const uint32_t RTB_REALM_NATMEM_DIRECT = 2u;   /* VM_DATA_NATMEM_DIRECT */

static inline bool RtbRealmCovers(const RtbRealmSnap &s, uint32_t fault_ea)
{
	return s.write != 0 && s.kind == RTB_REALM_NATMEM_DIRECT && s.width != 0 &&
	       fault_ea - s.ea < s.width;
}

static inline int RtbClassify(bool selftest_active, bool in_jit, bool owner_known,
                              bool realm_covers)
{
	if (selftest_active)
		return RTB_LANE_SELFTEST;
	if (in_jit && realm_covers)
		return RTB_LANE_IJIT_NATMEM;
	if (in_jit)
		return owner_known ? RTB_LANE_JIT_BLOCK : RTB_LANE_JIT_UNKNOWN;
	return RTB_LANE_HOST;
}

/* Host page index of a guest EA, or -1 outside the plan. */
static inline int RtbPageIndex(const RtbPlan &p, uint32_t ea)
{
	if (!p.valid || ea < p.lo || ea >= p.hi)
		return -1;
	return (int)((ea - p.lo) / p.host_page);
}

/* The positive control is live only when the probe was the FIRST trap the
 * guard ever took, it trapped exactly once, and the word is unchanged. */
static inline bool RtbSelfTestLive(uint64_t traps_before, uint64_t traps_after,
                                   uint32_t first_trap_ea, uint32_t probe_ea,
                                   uint32_t before_word, uint32_t after_word)
{
	return traps_before == 0 && traps_after == 1 && first_trap_ea == probe_ea &&
	       before_word == after_word;
}

#endif /* NS_RAMTOP_BAND_GUARD_H */
