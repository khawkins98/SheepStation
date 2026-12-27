/*
 * guest_data_mmu_live.cpp - Non-injectable live data-MMU transaction adapter.
 *
 * This file owns the only bridge from live architectural/backing state to a
 * resolved TranslationWitness. It sees CPU registers only through a private
 * execution-scope snapshot provider and adds no execution route. All entry and
 * geometry operations are confined to the CPU/init thread; PML and MMIO
 * registry updates are not concurrent APIs.
 */
#include "guest_data_mmu_live.hpp"
#include "ofci_guest_memory_live.hpp"
#include "core99_native_execution_live.hpp"
#include <vector>
#include <algorithm>
#include <new>
#include "guest_data_mmu_live_platform.h"
#include "../machine/guest_data_mmu_backend.h"
#include "mmio_bus.h"
#include "mmio_access_pc.h"
#include "machine_profile.h"
#include "paged_mmu_live.h"
#include "core99_native_aperture.h"
#include "core99_native_route.hpp"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "ns_lowmem_write_obs.h"

/* #1959 NS_LOWMEM_WRITE_OBS hook (default NULL = off; contract in ns_lowmem_write_obs.h).
 * Defined here, not in the observer, so the machine unit tests that link this file without
 * the observer still link.  g_lmwo_ea/g_lmwo_pc carry the CURRENT scalar request into
 * live_write_endpoint, whose token knows only the physical side; both are written and read
 * on the sole CPU thread inside one guest_data_mmu_execute_live call. */
ns_lmwo_hook_fn ns_lmwo_hook_gdm;
static uint32_t g_lmwo_ea, g_lmwo_pc;

/* #36 Item 10.2b: C-layout RAM geometry mirror published for ns_xlate_jit_leaf.c
 * (-mgeneral-regs-only Tier-1 fast-fill).  Kept in lockstep with g_geometry in
 * guest_data_mmu_live_register_geometry() and guest_data_mmu_live_reset_geometry(). */
#ifndef NS_XLATE_LEAF_GEO_DEFINED
#define NS_XLATE_LEAF_GEO_DEFINED
typedef struct ns_xlate_leaf_ram_extent {
	uint32_t base;
	uint32_t size;
	uintptr_t host_base;
	uint8_t present;
} ns_xlate_leaf_ram_extent_t;
typedef struct ns_xlate_leaf_geo {
	uint32_t valid;
	uint32_t ram_count;
	ns_xlate_leaf_ram_extent_t ram[2];
} ns_xlate_leaf_geo_t;
#endif
extern "C" ns_xlate_leaf_geo_t ns_xlate_leaf_geo_state = {};

namespace newsheep {
namespace nkdr {
namespace {

static const uint32_t kPteReferenced = 0x00000100u;
static const uint32_t kPteChanged = 0x00000080u;
static const uint32_t kPteRcMask = kPteReferenced | kPteChanged;
static const uint64_t kMmioIdentity = UINT64_C(0x4d4d494f00000000);
static const uint64_t kHostApertureIdentity = UINT64_C(0x4150455200000000);

/* ---- #1620 T8: NS_M18_DATA_TXN_HOST_APERTURE (DEFAULT ON since #1883) -------
 *
 * Default-on since #1883; NS_M18_DATA_TXN_HOST_APERTURE=0 is a temporary opt-out.
 * See ns_default_on_gate() below for why the default moved and what it cannot change.
 *
 * WHAT. With the gate on, live_classify_endpoint resolves a span that lies
 * wholly inside an aperture whose mapper ATTESTED host backing
 * (MMIOApertureSetHostBacking; today only the NewSheep display BAR0 at
 * 0x81000000+16 MiB, from main_unix.cpp M11) to a memory endpoint and reads /
 * writes the bytes through that host mapping -- the same NATMEM bytes SDL scans
 * out and the JIT's flat accessor already uses.
 *
 * WHY (technical). A PCI display BAR is VRAM: real hardware and QEMU mac99 both
 * back 0x81000000 with memory, so a DR=1 load that the guest's PTE/BAT resolves
 * there is an ordinary completed access. Our canonical transaction had no
 * endpoint for apertures at all ("the bus has no sealed whole-span aperture
 * endpoint API"), returned BackingUnsupported, and execute_loadstore turns that
 * into a host abort by design. #1620 T6/T6r measured exactly that twice:
 * `[GUEST-DATA-MMU] FATAL pc=00f15d34 ea=81008c38 txnReject=8`.
 * WHY (plain). The NanoKernel's MemRetry re-ran a guest load from video memory,
 * and instead of reading the pixel we killed the emulator.
 *
 * LIMITS, deliberate -- do not widen by accident:
 *  - Trapped MMIO still wins: MMIOBusResolveSpan and span_hits_trapped_mmio run
 *    FIRST, unchanged, so a device register is never read as memory.
 *  - An aperture WITHOUT an attestation (loud-mode unmapped BAR, the ATI shared
 *    aliases, any future aperture) keeps returning Unsupported. The registry
 *    kind alone does not establish host backing, so it is not used as proof.
 *  - A span that straddles the attested range edge is Unsupported.
 *  - The composite (multi-byte string/copy) transaction admits aperture endpoints
 *    for READS unconditionally (#1653) and for WRITES only under the separate
 *    NS_M18_COMPOSITE_APERTURE_WRITES gate (#1704, see below; default-on since
 *    #1883, =0 opts out). With
 *    that second gate off, a composite WRITE keeps refusing aperture endpoints,
 *    because the byte-store loop stores only through registered RAM extents and
 *    runs AFTER the coalesced R/C CAS, so admitting one would turn a reject into
 *    a Fatal after the R/C side effect. See composite_classify_endpoint for the
 *    full argument, including why the refusal cannot live in the stage shim.
 *  - This establishes BACKING, not the guest's translation: the PTE/BAT walk,
 *    protection and R/C handling are exactly as for RAM.
 * COST. Gate off: one cached int compare, only on the already-rejecting aperture branch
 * (ordinary RAM/ROM/MMIO endpoints never reach it). Gate on: a linear scan of the aperture
 * registry (at most MMIO_MAX_APERTURES) per aperture classification, revalidation and I/O.
 * WHAT IT DOES NOT MEASURE. It does not say the guest SHOULD be reading VRAM there (#1638
 * tracks why NK MemRetry re-runs a load from BAR0), and a zero reads/writes count on an arm
 * where no aperture access was attempted is not evidence the gate is inert.
 * Counters: `classified` counts endpoint classifications that matched an attested
 * aperture (a composite WRITE probe is counted and then refused); `reads`/`writes`
 * count endpoint I/O actually performed. NOTE: a composite decomposes into one
 * single-byte transaction per byte, so an admitted 16-byte vector load adds 16 to
 * both `classified` and `reads`. `classified - (reads + writes)` therefore counts
 * refused probes, which since #1653 means composite writes and revalidation
 * misses only -- it is no longer a count of composite FATALs. Since #1704 an
 * admitted composite write also adds one `writes` per byte, counted in the
 * executor's commit loop rather than in live_write_endpoint (a composite never
 * goes through that shim), so `classified - (reads + writes)` drops the
 * composite-write term whenever NS_M18_COMPOSITE_APERTURE_WRITES is on.
 * Printed at exit as
 * [DATA-TXN-HOST-APERTURE] SUMMARY and via guest_data_mmu_live_host_aperture_report(). */
static int s_host_aperture_gate = -1;   /* -1 unresolved, 0 off, 1 on */

/* ---- #1704: NS_M18_COMPOSITE_APERTURE_WRITES (DEFAULT ON since #1883) -------
 *
 * Default-on since #1883; NS_M18_COMPOSITE_APERTURE_WRITES=0 is a temporary
 * opt-out. See ns_default_on_gate() below for the reasoning.
 *
 * WHAT. A SECOND gate, on top of NS_M18_DATA_TXN_HOST_APERTURE, that admits a
 * composite (multi-byte) WRITE whose endpoints all land inside an ATTESTED
 * host-backed aperture, and commits those bytes through the attested host
 * pointer instead of through ram_extent_for_span(). Both gates must be armed;
 * this one alone changes nothing, because an aperture endpoint is only ever
 * classified at all when the T8 gate above is on.
 *
 * WHY (technical). #1704 measured, 4/4 on the VM-on v02.27 heavy-finder arm:
 *   [GUEST-DATA-MMU] FATAL pc=3f975e5c op=7de061ce ea=81044ec0 width=16
 *                    composite=3 reject=8
 * op=7de061ce is primary 31 / XO 231 = stvx, a 16-byte AltiVec vector store into
 * the display BAR0 aperture (0x81000000 + 16 MiB). reject=8 is
 * BackingUnsupported: the composite classifier refused the endpoint because the
 * commit loop can only store through registered RAM extents, which an aperture
 * PA is outside by construction. The same run completed 1,285,420 SCALAR writes
 * to the same attested apertures, so the aperture is attested, host-backed and
 * writable; it is only the composite path that refuses.
 * WHY (plain). QuickDraw blits the desktop with an AltiVec lvx/stvx loop. #1690
 * taught the emulator to read those pixels; without this it still kills itself
 * on the matching store, so the desktop draws and then aborts.
 *
 * ORDERING, the reason this is a gate and not a one-line widening. The commit
 * path publishes R/C bits (and sets side_effect_started) BEFORE the byte-store
 * loop. A refusal partway through that loop would therefore be a Fatal with the
 * guest's PTE already mutated -- strictly worse than today's clean reject. Two
 * defences, both unconditional (they also harden the pre-existing RAM path):
 *   1. guest_data_mmu_execute_composite_live resolves EVERY byte's destination
 *      host pointer BEFORE the R/C CAS loop and rejects the whole transaction
 *      cleanly if any byte fails. A write this gate admits therefore cannot be
 *      the thing that turns a reject into a post-side-effect Fatal.
 *   2. The store loop itself resolves all destinations into an array first and
 *      only then stores, so no refusal can ever leave a partially written span.
 *      A 16-byte store that lands 8 bytes and then refuses would be silent
 *      corruption, which is worse than an abort.
 *
 * WHAT THIS DOES NOT ESTABLISH. It establishes host BACKING for the destination,
 * not that the guest's translation is right and not that the guest SHOULD be
 * blitting there (#1638/#1621 own that). It does NOT widen attestation: an
 * unattested aperture, a span straddling the attested edge, and trapped MMIO all
 * stay refused in both directions, and a composite write is still refused
 * outright when this gate is off (=0). It does not make a post-CAS revalidation
 * failure survivable -- that is still Fatal, identically so for an ordinary RAM
 * endpoint, and is neither introduced nor widened here.
 * COST. Gate off: one cached int compare on the already-rejecting aperture write
 * branch. The env is latched once (#1634: an uncached getenv was once 66% of the
 * CPU thread), like the T8 gate above. */
static int s_composite_aperture_write_gate = -1;  /* -1 unresolved, 0 off, 1 on */
static const char *s_host_aperture_gate_source = "unread";
static const char *s_composite_aperture_write_gate_source = "unread";

/* #1883: both aperture gates are DEFAULT ON; "=0" is a temporary opt-out.
 *
 * Resolution: unset or empty -> on, source=default; "1" -> on, source=env;
 * "0" -> off, source=env (the opt-out); anything else -> on,
 * source=default-unrecognised-env. A typo must not silently restore the
 * abort, so an unrecognised value takes the default and the receipt says so.
 *
 * WHY (technical). With either gate off, an attested host-backed aperture
 * endpoint (today only the NewSheep display BAR0) is classified Unsupported,
 * the canonical DR=1 transaction returns BackingUnsupported, and every
 * production caller in ppc-execute.cpp turns that into [GUEST-DATA-MMU] FATAL
 * and abort(). So the only runs this default can change are runs that would
 * otherwise have aborted at that FATAL. The one exception is
 * NS_MEMRETRY_TOKEN_ROUTE (default on since #1883), whose token-matched retry
 * converts BackingUnsupported into a translation-miss DSI; there a scalar
 * aperture access now completes instead of faulting, as it already did on the
 * recipe arm, which arms both gates explicitly. Measured necessity on the VM-on
 * v02.27 recipe arm: T8 off is the #1620 T6/T6r FATAL (txnReject=8); composite
 * writes off is the #1704 stvx FATAL (composite=3 reject=8), runs B and C3 and
 * the #1704 control.
 * WHY (plain). The framebuffer is ordinary host memory. With the gates off,
 * the emulator killed itself when the guest drew to it through the MMU.
 * WHY THE OPT-OUT IS RETAINED (temporarily): it is the only way to reproduce a
 * pre-flip run on a post-flip binary. It is not a supported configuration and
 * should be removed once no open comparison needs it.
 * SCOPE, deliberately unchanged: attestation is not widened, trapped MMIO and
 * unattested apertures stay rejected, and nothing here makes any run take the
 * canonical DR=1 route more often -- admission is decided elsewhere
 * (ppc_data_needs_canonical_dr1). Do not read "default on" as "the canonical
 * route is on".
 *
 * Latched once, like every gate here: #1634 measured an uncached getenv at ~66%
 * of the CPU thread, and these are consulted per aperture endpoint. */
static int ns_default_on_gate(const char *name, const char **out_source)
{
	const char *e = getenv(name);
	if (!e || !*e) {
		*out_source = "default";
		return 1;
	}
	if (strcmp(e, "1") == 0) {
		*out_source = "env";
		return 1;
	}
	if (strcmp(e, "0") == 0) {
		*out_source = "env";
		return 0;
	}
	*out_source = "default-unrecognised-env";
	return 1;
}

/* Resolving this gate does NOT arm anything on its own -- an aperture endpoint
 * only exists when NS_M18_DATA_TXN_HOST_APERTURE is also on -- so with that gate
 * opted out this is never consulted for an endpoint. Its state and source are
 * reported on the [DATA-TXN-HOST-APERTURE] ARMED line and the exit SUMMARY. */
static bool composite_aperture_write_gate_on(void)
{
	if (__builtin_expect(s_composite_aperture_write_gate < 0, 0))
		s_composite_aperture_write_gate = ns_default_on_gate(
			"NS_M18_COMPOSITE_APERTURE_WRITES",
			&s_composite_aperture_write_gate_source);
	return s_composite_aperture_write_gate == 1;
}

static uint64_t g_host_aperture_classified = 0;
static uint64_t g_host_aperture_reads = 0;
static uint64_t g_host_aperture_writes = 0;

static void host_aperture_report(void)
{
	fprintf(stderr, "[DATA-TXN-HOST-APERTURE] SUMMARY classified=%llu reads=%llu "
	        "writes=%llu gate_source=%s composite_writes=%s composite_writes_source=%s "
	        "(classified includes refused composite probes; reads/writes "
	        "are completed endpoint I/O on attested host-backed apertures, counted "
	        "once per BYTE, so one 16-byte vector access adds 16)\n",
	        (unsigned long long)g_host_aperture_classified,
	        (unsigned long long)g_host_aperture_reads,
	        (unsigned long long)g_host_aperture_writes,
	        s_host_aperture_gate_source,
	        s_composite_aperture_write_gate == 1 ? "on"
	            : (s_composite_aperture_write_gate == 0 ? "off" : "unread"),
	        s_composite_aperture_write_gate_source);
	fflush(stderr);
}

static bool host_aperture_gate_on(void)
{
	if (__builtin_expect(s_host_aperture_gate < 0, 0)) {
		/* #1883: default ON; see ns_default_on_gate() for the resolution rules
		 * and why the default moved. Printed at the FIRST aperture endpoint
		 * classification, not at startup, so a run that never classifies an
		 * aperture endpoint prints neither line. That silence means the gate was
		 * never consulted; it is not a receipt that it was on or off. */
		s_host_aperture_gate = ns_default_on_gate(
			"NS_M18_DATA_TXN_HOST_APERTURE", &s_host_aperture_gate_source);
		if (s_host_aperture_gate) {
			uint8_t *host = 0;
			int index = -1;
			const bool fb = MMIOApertureHostSpan(0x81000000u, 1u, &host, &index);
			const bool composite_writes = composite_aperture_write_gate_on();
			/* This banner is in-band documentation of what is actually admitted;
			 * a reader greps it to know the shape of the widening. Keep it in step
			 * with composite_classify_endpoint, including the #1704 sub-gate.
			 * e2e/run_writable_volumes.py parses the substrings
			 * "[DATA-TXN-HOST-APERTURE] ARMED", "which is ARMED", "attested=" and
			 * "index=", so keep those spelled exactly. */
			fprintf(stderr, "[DATA-TXN-HOST-APERTURE] ARMED (#1620 T8) source=%s "
			        "canonical DR=1 "
			        "scalar transactions and composite READS back attested host "
			        "apertures; trapped MMIO and unattested apertures stay rejected; "
			        "composite WRITES back attested apertures only with "
			        "NS_M18_COMPOSITE_APERTURE_WRITES on (#1704), which is %s "
			        "(source=%s; default on since #1883, =0 opts out). "
			        "probe 0x81000000 attested=%d index=%d\n",
			        s_host_aperture_gate_source,
			        composite_writes ? "ARMED" : "off",
			        s_composite_aperture_write_gate_source,
			        fb ? 1 : 0, index);
			fflush(stderr);
			atexit(host_aperture_report);
		} else {
			fprintf(stderr, "[DATA-TXN-HOST-APERTURE] OFF (OPT-OUT, retained "
			        "temporarily; NS_M18_DATA_TXN_HOST_APERTURE=0) source=%s: an "
			        "attested host aperture endpoint is refused as BackingUnsupported, "
			        "which the canonical DR=1 callers turn into a FATAL abort; the "
			        "NS_M18_COMPOSITE_APERTURE_WRITES sub-gate is not consulted "
			        "(#1620 T8, #1883)\n", s_host_aperture_gate_source);
			fflush(stderr);
		}
	}
	return s_host_aperture_gate == 1;
}

static bool host_aperture_span(uint32_t pa, uint32_t width, uint8_t **out_host,
                               int *out_index)
{
	return host_aperture_gate_on() &&
	       MMIOApertureHostSpan(pa, width, out_host, out_index);
}

struct LiveGeometryState {
	LiveGeometryState()
		: configured(false), poisoned(false), generation(1), geometry() {}
	bool configured;
	bool poisoned;
	uint64_t generation;
	internal::GuestDataMmuPhysicalGeometry geometry;
};

static LiveGeometryState g_geometry;

static void publish_xlate_leaf_geo(void)
{
	ns_xlate_leaf_geo_state.valid = (g_geometry.configured && !g_geometry.poisoned) ? 1u : 0u;
	ns_xlate_leaf_geo_state.ram_count = g_geometry.geometry.ram_count;
	for (uint32_t i = 0; i < 2u; ++i) {
		ns_xlate_leaf_geo_state.ram[i].base = g_geometry.geometry.ram[i].base;
		ns_xlate_leaf_geo_state.ram[i].size = g_geometry.geometry.ram[i].size;
		ns_xlate_leaf_geo_state.ram[i].host_base = g_geometry.geometry.ram[i].host_base;
		ns_xlate_leaf_geo_state.ram[i].present = g_geometry.geometry.ram[i].present ? 1u : 0u;
	}
}

static bool physical_span_valid(uint32_t pa, uint32_t length)
{
	return length != 0 &&
	       static_cast<uint64_t>(pa) + length <= UINT64_C(0x100000000);
}

static bool extent_valid(const internal::GuestDataMmuPhysicalExtent &extent)
{
	if (!extent.present || extent.size == 0)
		return false;
	const uint64_t end = static_cast<uint64_t>(extent.base) + extent.size;
	if (end > UINT64_C(0x100000000))
		return false;
	/* The PTE CAS operates on a naturally aligned host uint32. Registered
	 * mappings must preserve at least the low three address bits. host_base is a
	 * coordinate, not a nullable handle: zero is valid under REAL_ADDRESSING. */
	return (extent.host_base & 7u) ==
	       (static_cast<uintptr_t>(extent.base) & 7u);
}

static bool extents_overlap(const internal::GuestDataMmuPhysicalExtent &a,
	                        const internal::GuestDataMmuPhysicalExtent &b)
{
	const uint64_t a_end = static_cast<uint64_t>(a.base) + a.size;
	const uint64_t b_end = static_cast<uint64_t>(b.base) + b.size;
	return static_cast<uint64_t>(a.base) < b_end &&
	       static_cast<uint64_t>(b.base) < a_end;
}

static bool geometry_valid(
	const internal::GuestDataMmuPhysicalGeometry &geometry)
{
	if (geometry.ram_count == 0 || geometry.ram_count > 2 ||
	    !extent_valid(geometry.rom))
		return false;
	for (uint8_t i = 0; i < geometry.ram_count; ++i) {
		if (!extent_valid(geometry.ram[i]) ||
		    extents_overlap(geometry.ram[i], geometry.rom))
			return false;
		for (uint8_t j = 0; j < i; ++j)
			if (extents_overlap(geometry.ram[i], geometry.ram[j]))
				return false;
	}
	return true;
}

static bool span_in_extent(
	const internal::GuestDataMmuPhysicalExtent &extent,
	uint32_t pa, uint32_t width, uint8_t **out_host)
{
	if (!physical_span_valid(pa, width) || pa < extent.base)
		return false;
	const uint64_t offset = static_cast<uint64_t>(pa) - extent.base;
	if (offset + width > extent.size)
		return false;
	if (out_host)
		*out_host = reinterpret_cast<uint8_t *>(
			extent.host_base + static_cast<uintptr_t>(offset));
	return true;
}

static int ram_extent_for_span(uint32_t pa, uint32_t width, uint8_t **out_host)
{
	if (!g_geometry.configured || g_geometry.poisoned)
		return -1;
	for (uint8_t i = 0; i < g_geometry.geometry.ram_count; ++i)
		if (span_in_extent(g_geometry.geometry.ram[i], pa, width, out_host))
			return static_cast<int>(i);
	return -1;
}

static bool rom_span(uint32_t pa, uint32_t width, uint8_t **out_host)
{
	return g_geometry.configured && !g_geometry.poisoned &&
	       span_in_extent(g_geometry.geometry.rom, pa, width, out_host);
}

static uint32_t load_be32_bytes(const uint8_t *p)
{
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

static uint32_t load_be32_bytes_volatile(const volatile uint8_t *p)
{
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

/* Both predicates are pure "does this span touch device space" questions: no
 * device handler runs here, so answering them once for the whole span instead
 * of once per byte is a cost change, not a semantic one (#1151 AY). The bus
 * helpers below keep the per-byte behaviour when NS_MMIO_SPAN_FAST is unset. */
/* CALL-SITE CENSUS (#1151 BA), NS_MMIO_SPAN_CENSUS=1, default-off. The bus-side
 * census counts how many span classifications happen and what they resolve to;
 * this one says WHICH of this file's predicates issued them. Counters only. */
enum GdmSpanSite {
	kSiteWritableRamSpanOwner = 0,
	kSiteLiveReadPhysBe32,
	kSiteLiveClassifyEndpoint,
	kSiteLivePteCas,
	kSiteReadableMemorySpan,
	kSiteReadableMemorySpanCurrent,
	kSiteRamCasWord,
	kSiteCount
};
static const char *const kGdmSpanSiteName[kSiteCount] = {
	"writable_ram_span_owner", "live_read_phys_be32", "live_classify_endpoint",
	"live_compare_exchange_pte1_be32", "readable_memory_span",
	"readable_memory_span_current", "compare_exchange_be32_ram_word"
};
static uint64_t g_gdm_span_site_calls[kSiteCount];
static uint64_t g_gdm_span_site_hits[kSiteCount];
static int s_gdm_span_census = -1;

static void gdm_span_census_dump(void)
{
	for (int i = 0; i < kSiteCount; i++)
		fprintf(stderr, "[MMIO-CENSUS-SITE] %-32s calls=%llu hits=%llu\n",
		        kGdmSpanSiteName[i],
		        (unsigned long long)g_gdm_span_site_calls[i],
		        (unsigned long long)g_gdm_span_site_hits[i]);
}

static bool gdm_span_census_enabled(void)
{
	if (s_gdm_span_census < 0) {
		const char *e = getenv("NS_MMIO_SPAN_CENSUS");
		s_gdm_span_census = (e && e[0] && e[0] != '0') ? 1 : 0;
		if (s_gdm_span_census) {
			atexit(gdm_span_census_dump);
			fprintf(stderr, "[MMIO] guest-data-MMU span call-site census armed\n");
		}
	}
	return s_gdm_span_census == 1;
}

/* Both predicates are pure "does this span touch device space" questions: no
 * device handler runs here, so answering them once for the whole span instead
 * of once per byte is a cost change, not a semantic one (#1151 AY). The bus
 * helpers below keep the per-byte behaviour when NS_MMIO_SPAN_FAST is unset. */
/* Unconditional query odometer (#1151 BC).  One non-atomic increment beside a
 * call that costs tens of nanoseconds; it exists so a test can assert HOW MANY
 * ownership queries a receipt operation issues, which is the property this
 * lane changes and which no differential test can observe. */
static uint64_t g_gdm_span_query_count = 0;

static bool span_hits_trapped_mmio(uint32_t pa, uint32_t width, int site)
{
	g_gdm_span_query_count++;
	if (gdm_span_census_enabled())
		g_gdm_span_site_calls[site]++;
	if (!mmio_bus_active)
		return false;
	const bool hit = MMIOBusSpanIntersects(pa, width);
	if (hit && s_gdm_span_census == 1)
		g_gdm_span_site_hits[site]++;
	return hit;
}

static bool span_hits_mmio_aperture(uint32_t pa, uint32_t width)
{
	return MMIOApertureSpanInRange(pa, width);
}

static uint64_t receipt_mix(uint64_t value)
{
	value ^= value >> 30;
	value *= UINT64_C(0xbf58476d1ce4e5b9);
	value ^= value >> 27;
	value *= UINT64_C(0x94d049bb133111eb);
	return value ^ (value >> 31);
}

static uint64_t writable_span_seal(uint32_t pa, uint32_t length,
	                                uint8_t extent_identity,
	                                uint64_t geometry_generation)
{
	uint64_t value = UINT64_C(0x5350414e5f52414d);
	value ^= (static_cast<uint64_t>(pa) << 32) | length;
	value ^= geometry_generation +
	         static_cast<uint64_t>(extent_identity) *
	             UINT64_C(0x9e3779b97f4a7c15);
	return receipt_mix(value);
}

static uint64_t be32_word_seal(uint32_t pa, uint32_t value,
	                           uint64_t span_seal)
{
	return receipt_mix(UINT64_C(0x424533325f574f52) ^ span_seal ^
	                   (static_cast<uint64_t>(pa) << 32) ^ value);
}

static uint64_t readable_memory_span_seal(
	uint32_t pa, uint32_t length, internal::GuestDataMmuMemoryKind kind,
	uint8_t extent_identity, uint64_t geometry_generation)
{
	uint64_t value = UINT64_C(0x5350414e5f4d454d);
	value ^= (static_cast<uint64_t>(pa) << 32) | length;
	value ^= static_cast<uint64_t>(kind) << 56;
	value ^= geometry_generation +
	         static_cast<uint64_t>(extent_identity) *
	             UINT64_C(0x9e3779b97f4a7c15);
	return receipt_mix(value);
}

/* ---- #1151 BC: one ownership query per receipt operation ----------------
 *
 * WHAT THE REPEATS PROTECT.  Every predicate below is a pure question about a
 * static registry plus this file's own geometry record: span_hits_trapped_mmio
 * and span_hits_mmio_aperture only read the MMIO region/aperture tables (no
 * device handler, no lock, no ordering), and ram_extent_for_span / rom_span
 * only read g_geometry.  This file's contract, stated in its own header, is
 * that "all entry and geometry operations are confined to the CPU/init thread;
 * PML and MMIO registry updates are not concurrent APIs."  So two of these
 * queries issued for the SAME span with no intervening entry, geometry or
 * registry operation are guaranteed to return the same verdict and the same
 * host pointer: the second one is arithmetic, not evidence.
 *
 * WHAT IS PRESERVED.  The load-bearing part of the repetition is the bracket
 * around the actual byte load - ownership is proven, the bytes are read, and
 * ownership plus the value are proven again by a SEPARATE public call from the
 * caller (capture_be32_ram_word then be32_ram_word_current).  That bracket is
 * untouched; between its two halves the caller does run other code.  Only the
 * back-to-back repeats INSIDE one call, with nothing between them, are dropped.
 * The non-query half of each revalidation (seal recomputation, geometry
 * configured/poisoned/generation) is preserved verbatim below. */
/* Gate: GRADUATED to NewWorld-default-ON (#1151).  WHY: this is the third of
 * the three span predicates measured together in
 * docs/newworld-boot/I1151-GATES-COMBINED.md -- direct A/B, both arms
 * instrumented so the instruments cancel, launched into two slots 3 s apart so
 * foreign host load is shared: 3.03x guest instructions retired in the same
 * 170 s, classifications per dispatch 41.46 -> 5.02, cache hit rate 94.96%,
 * 0 MIXED verdicts, 0 byte-mismatches, and the control that matters -- the
 * insns_per_disp block shape -- unchanged at 1.41.  The four gates
 * (NS_GDM_SPAN_ONCE, NS_MMIO_SPAN_FAST, NS_MMIO_SPAN_HULL, NS_IJIT_CACHE) form
 * ONE dependency chain and were validated as ONE configuration; graduate or
 * revert them together, never singly.
 * THIS IS CPU, NOT PROGRESS: the #1151 park signature is unchanged.
 * SPELLING CHANGE, deliberate: this reader used to accept the literal "1" only.
 * It now follows MachineFrontierGate's catalog-wide contract -- absent/empty
 * means on for NewWorld and off for paravirtual, "0" means off, any other
 * non-empty value means on -- so one spelling rule governs every graduated
 * gate instead of this one site having a private one.  The receipt below is
 * printed unconditionally, so an ABSENT line means "never evaluated" and is
 * distinguishable from armed=0. */
static int s_gdm_span_once = -1;

static bool span_once_enabled_impl(void)
{
	if (s_gdm_span_once < 0) {
		s_gdm_span_once = MachineFrontierGate("NS_GDM_SPAN_ONCE") ? 1 : 0;
		fprintf(stderr,
		        "[MMIO] guest-data-MMU single-query receipts armed=%d"
		        " (NS_GDM_SPAN_ONCE)\n", s_gdm_span_once);
	}
	return s_gdm_span_once == 1;
}

static bool writable_ram_span_owner(uint32_t pa, uint32_t length,
	                                 uint8_t *out_extent_identity,
	                                 uint8_t **out_host)
{
	if (length > internal::kGuestDataMmuWritableRamSpanMax ||
	    !physical_span_valid(pa, length) ||
	    span_hits_trapped_mmio(pa, length, kSiteWritableRamSpanOwner) ||
	    span_hits_mmio_aperture(pa, length))
		return false;
	const int extent = ram_extent_for_span(pa, length, out_host);
	if (extent < 0)
		return false;
	if (out_extent_identity)
		*out_extent_identity = static_cast<uint8_t>(extent + 1);
	return true;
}

static uint64_t load_scalar(const uint8_t *p, uint8_t width,
	                        GuestByteOrder order)
{
	uint64_t value = 0;
	if (order == GuestByteOrder::BigEndian) {
		for (uint8_t i = 0; i < width; ++i)
			value = (value << 8) | p[i];
	} else {
		for (uint8_t i = 0; i < width; ++i)
			value |= static_cast<uint64_t>(p[i]) << (i * 8u);
	}
	return value;
}

static void store_scalar(uint8_t *p, uint8_t width, GuestByteOrder order,
	                     uint64_t value)
{
	if (order == GuestByteOrder::BigEndian) {
		for (uint8_t i = 0; i < width; ++i)
			p[width - 1u - i] = static_cast<uint8_t>(value >> (i * 8u));
	} else {
		for (uint8_t i = 0; i < width; ++i)
			p[i] = static_cast<uint8_t>(value >> (i * 8u));
	}
}

static uint64_t reverse_width(uint64_t value, uint8_t width)
{
	uint64_t reversed = 0;
	for (uint8_t i = 0; i < width; ++i) {
		reversed = (reversed << 8) | (value & 0xffu);
		value >>= 8;
	}
	return reversed;
}

struct LiveContext {
	LiveContext()
		: cpu_snapshot(), pml_snapshot(), endpoint(), endpoint_present(false), mmio_span(),
		  pte_mutated(false), mutated_pte1_address(0), mutated_pte1_value(0), fault_pc(0) {}
	internal::GuestDataMmuCpuSnapshot cpu_snapshot;
	paged_mmu_arch_state_t pml_snapshot;
	DataEndpointToken endpoint;
	bool endpoint_present;
	MMIOResolvedSpan mmio_span;
	core99::NativeSpan core99_span;
	bool pte_mutated;
	uint32_t mutated_pte1_address;
	uint32_t mutated_pte1_value;
	uint32_t fault_pc;
};

static bool arch_state_equal(const paged_mmu_arch_state_t &a,
	                         const paged_mmu_arch_state_t &b)
{
	if (a.sdr1 != b.sdr1 || a.msr != b.msr ||
	    a.mapping_generation != b.mapping_generation)
		return false;
	for (unsigned i = 0; i < 16; ++i)
		if (a.sr[i] != b.sr[i] || a.bat[i] != b.bat[i])
			return false;
	return true;
}

static bool cpu_pml_register_parity(
	const paged_mmu_arch_state_t &cpu,
	const paged_mmu_arch_state_t &pml)
{
	if (cpu.sdr1 != pml.sdr1 || cpu.msr != pml.msr)
		return false;
	for (unsigned i = 0; i < 16; ++i)
		if (cpu.sr[i] != pml.sr[i] || cpu.bat[i] != pml.bat[i])
			return false;
	return true;
}

enum class LivePairStatus {
	Same,
	Changed,
	Failure
};

static LivePairStatus capture_live_pair(
	internal::GuestDataMmuCpuSnapshot *out_cpu,
	paged_mmu_arch_state_t *out_pml)
{
	if (!out_cpu || !out_pml ||
	    !internal::guest_data_mmu_live_capture_cpu_snapshot(out_cpu) ||
	    !pml_live_try_arch_state(out_pml))
		return LivePairStatus::Failure;
	if (!cpu_pml_register_parity(out_cpu->state, *out_pml))
		return LivePairStatus::Changed;
	/* The walker consumes CPU registers. PML contributes only its diagnostic
	 * generation after exact parity proves that its shadow corroborates them. */
	out_cpu->state.mapping_generation = out_pml->mapping_generation;
	return LivePairStatus::Same;
}

static LivePairStatus live_pair_current(const LiveContext &context)
{
	internal::GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	const LivePairStatus status = capture_live_pair(&cpu, &pml);
	if (status != LivePairStatus::Same)
		return status;
	if (cpu.owner_cookie != context.cpu_snapshot.owner_cookie ||
	    cpu.scope_serial != context.cpu_snapshot.scope_serial ||
	    !arch_state_equal(cpu.state, context.cpu_snapshot.state) ||
	    !arch_state_equal(pml, context.pml_snapshot))
		return LivePairStatus::Changed;
	return LivePairStatus::Same;
}

static bool live_read_phys_be32(void *, uint32_t pa, uint32_t *out_value)
{
	uint8_t *host = 0;
	if (!out_value || (pa & 3u) != 0 ||
	    span_hits_trapped_mmio(pa, 4, kSiteLiveReadPhysBe32) ||
	    span_hits_mmio_aperture(pa, 4) ||
	    ram_extent_for_span(pa, 4, &host) < 0)
		return false;
	*out_value = load_be32_bytes(host);
	return true;
}

static DataArchStateRevalidation live_arch_state_current(
	void *opaque, const paged_mmu_arch_state_t *expected)
{
	LiveContext *context = static_cast<LiveContext *>(opaque);
	if (!context || !expected ||
	    !arch_state_equal(*expected, context->cpu_snapshot.state))
		return DataArchStateRevalidation::Failure;
	const LivePairStatus status = live_pair_current(*context);
	if (status == LivePairStatus::Same)
		return DataArchStateRevalidation::Same;
	return status == LivePairStatus::Changed
		? DataArchStateRevalidation::Changed
		: DataArchStateRevalidation::Failure;
}

static DataEndpointStatus live_classify_endpoint(
	void *opaque, uint32_t pa, uint8_t width, bool write_access,
	DataEndpointToken *out_token)
{
	LiveContext *context = static_cast<LiveContext *>(opaque);
	if (!context || !out_token || !g_geometry.configured || g_geometry.poisoned)
		return DataEndpointStatus::Failure;
	DataEndpointToken token;
	MMIOResolvedSpan span;
	// Fixed physical-only Core99 endpoint. Never publish this in the legacy bus:
	// its EA-first classifiers would bypass a changed guest map or denied store.
	// The canonical walk has already selected this PA and checked permission.
	if (core99::native_aperture().intersects(pa, width)) {
		if (!core99::native_aperture().capture(pa, width, write_access,
		                                      &context->core99_span))
			return DataEndpointStatus::Unsupported;
		token.kind = DataEndpointKind::Mmio;
		token.identity = UINT64_C(0x434f52453939);
	} else if (mmio_bus_active && MMIOBusResolveSpan(pa, width, &span)) {
		/* Other trapped MMIO keeps its existing physical ownership path. */
		token.kind = DataEndpointKind::Mmio;
		token.identity = kMmioIdentity |
			static_cast<uint32_t>(span.region_index());
		context->mmio_span = span;
	} else if (span_hits_trapped_mmio(pa, width, kSiteLiveClassifyEndpoint)) {
		return DataEndpointStatus::Span;
	} else if (span_hits_mmio_aperture(pa, width)) {
		/* #1620 T8: only an ATTESTED host-backed aperture, gate on; see the
		 * block comment at kHostApertureIdentity for the limits. */
		uint8_t *host = 0;
		int index = -1;
		if (!host_aperture_span(pa, width, &host, &index))
			return DataEndpointStatus::Unsupported;
		token.kind = DataEndpointKind::Ram;
		token.identity = kHostApertureIdentity | static_cast<uint32_t>(index);
		++g_host_aperture_classified;
	} else {
		uint8_t *host = 0;
		const int ram_index = ram_extent_for_span(pa, width, &host);
		if (ram_index >= 0) {
			token.kind = DataEndpointKind::Ram;
			token.identity = static_cast<uint64_t>(ram_index + 1);
		} else if (rom_span(pa, width, &host)) {
			if (write_access)
				return DataEndpointStatus::ReadOnly;
			token.kind = DataEndpointKind::Rom;
			token.identity = UINT64_C(0x524f4d);
		} else {
			return DataEndpointStatus::Unsupported;
		}
	}
	token.pa = pa;
	token.width = width;
	token.generation = g_geometry.generation;
	context->endpoint = token;
	context->endpoint_present = true;
	*out_token = token;
	return DataEndpointStatus::Resolved;
}

static bool same_token(const DataEndpointToken &a, const DataEndpointToken &b)
{
	return a.kind == b.kind && a.pa == b.pa && a.width == b.width &&
	       a.identity == b.identity && a.generation == b.generation;
}

static DataEndpointRevalidation live_endpoint_current(
	void *opaque, const DataEndpointToken *token)
{
	LiveContext *context = static_cast<LiveContext *>(opaque);
	if (!context || !token || !context->endpoint_present ||
	    !same_token(*token, context->endpoint))
		return DataEndpointRevalidation::Failure;
	if (!g_geometry.configured || g_geometry.poisoned ||
	    token->generation != g_geometry.generation)
		return DataEndpointRevalidation::Changed;
	uint8_t *host = 0;
	switch (token->kind) {
	case DataEndpointKind::Ram: {
		if ((token->identity & ~UINT64_C(0xffffffff)) == kHostApertureIdentity) {
			int ap = -1;
			return host_aperture_span(token->pa, token->width, &host, &ap) &&
			       token->identity == (kHostApertureIdentity |
			                           static_cast<uint32_t>(ap))
				? DataEndpointRevalidation::Same
				: DataEndpointRevalidation::Changed;
		}
		const int index = ram_extent_for_span(token->pa, token->width, &host);
		return index >= 0 && token->identity == static_cast<uint64_t>(index + 1)
			? DataEndpointRevalidation::Same
			: DataEndpointRevalidation::Changed;
	}
	case DataEndpointKind::Rom:
		return token->identity == UINT64_C(0x524f4d) &&
		       rom_span(token->pa, token->width, &host)
			? DataEndpointRevalidation::Same
			: DataEndpointRevalidation::Changed;
	case DataEndpointKind::Mmio:
		if (token->identity == UINT64_C(0x434f52453939))
			return core99::native_aperture().current(context->core99_span)
				? DataEndpointRevalidation::Same
				: DataEndpointRevalidation::Changed;
		return token->identity == (kMmioIdentity |
		       static_cast<uint32_t>(context->mmio_span.region_index())) &&
		       MMIOBusResolvedSpanCurrent(&context->mmio_span)
			? DataEndpointRevalidation::Same
			: DataEndpointRevalidation::Changed;
	case DataEndpointKind::Invalid:
		break;
	}
	return DataEndpointRevalidation::Failure;
}

static DataPteCasStatus live_compare_exchange_pte1_be32(
	void *opaque, uint32_t pa, uint32_t expected, uint32_t desired,
	uint32_t *out_observed)
{
	uint8_t *bytes = 0;
	LiveContext *context = static_cast<LiveContext *>(opaque);
	if (!context || !out_observed || (pa & 3u) != 0 ||
	    span_hits_trapped_mmio(pa, 4, kSiteLivePteCas) ||
	    span_hits_mmio_aperture(pa, 4) ||
	    ram_extent_for_span(pa, 4, &bytes) < 0 ||
	    (reinterpret_cast<uintptr_t>(bytes) & 3u) != 0)
		return DataPteCasStatus::Failure;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	uint32_t raw_expected = __builtin_bswap32(expected);
	const uint32_t raw_desired = __builtin_bswap32(desired);
#else
	uint32_t raw_expected = expected;
	const uint32_t raw_desired = desired;
#endif
	const bool exchanged = __atomic_compare_exchange_n(
		reinterpret_cast<uint32_t *>(bytes), &raw_expected, raw_desired, false,
		__ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	*out_observed = __builtin_bswap32(raw_expected);
#else
	*out_observed = raw_expected;
#endif
	if (exchanged) {
		context->pte_mutated = true;
		context->mutated_pte1_address = pa;
		context->mutated_pte1_value = desired;
		return DataPteCasStatus::Exchanged;
	}
	return DataPteCasStatus::Mismatch;
}

static bool live_read_endpoint(void *opaque, const DataEndpointToken *token,
	                           GuestByteOrder order, uint64_t *out_value)
{
	if (!out_value || live_endpoint_current(opaque, token) !=
	                      DataEndpointRevalidation::Same)
		return false;
	LiveContext *context = static_cast<LiveContext *>(opaque);
	if (token->kind == DataEndpointKind::Mmio) {
		MMIOAccessPCScope apc(context->fault_pc, "mmu");
		uint64_t value = 0;
		const bool ok = token->identity == UINT64_C(0x434f52453939)
			? core99::native_aperture().read(context->core99_span, &value)
			: MMIOBusReadResolvedStrict(&context->mmio_span, &value);
		if (!ok)
			return false;
		*out_value = order == GuestByteOrder::LittleEndian
			? reverse_width(value, token->width) : value;
		return true;
	}
	uint8_t *host = 0;
	if (token->kind == DataEndpointKind::Ram &&
	    (token->identity & ~UINT64_C(0xffffffff)) == kHostApertureIdentity) {
		int ap = -1;
		if (!host_aperture_span(token->pa, token->width, &host, &ap))
			return false;
		++g_host_aperture_reads;
	} else if (token->kind == DataEndpointKind::Ram) {
		if (ram_extent_for_span(token->pa, token->width, &host) < 0)
			return false;
	} else if (token->kind == DataEndpointKind::Rom) {
		if (!rom_span(token->pa, token->width, &host))
			return false;
	} else {
		return false;
	}
	*out_value = load_scalar(host, token->width, order);
	return true;
}

static bool live_write_endpoint(void *opaque, const DataEndpointToken *token,
	                            GuestByteOrder order, uint64_t value)
{
	if (live_endpoint_current(opaque, token) !=
	    DataEndpointRevalidation::Same)
		return false;
	LiveContext *context = static_cast<LiveContext *>(opaque);
	if (token->kind == DataEndpointKind::Mmio) {
		MMIOAccessPCScope apc(context->fault_pc, "mmu");
		const uint64_t device_value = order == GuestByteOrder::LittleEndian
			? reverse_width(value, token->width) : value;
		if (token->identity == UINT64_C(0x434f52453939))
			return core99::native_aperture().write(context->core99_span,
			                                        device_value);
		return MMIOBusWriteResolvedStrict(&context->mmio_span, device_value);
	}
	if (token->kind != DataEndpointKind::Ram)
		return false;
	uint8_t *host = 0;
	if ((token->identity & ~UINT64_C(0xffffffff)) == kHostApertureIdentity) {
		int ap = -1;
		if (!host_aperture_span(token->pa, token->width, &host, &ap))
			return false;
		++g_host_aperture_writes;
	} else if (ram_extent_for_span(token->pa, token->width, &host) < 0) {
		return false;
	} else if (__builtin_expect(ns_lmwo_hook_gdm != 0, 0)) {
		/* #1959: a canonical (PTE-routed) RAM store.  Every lane's CANONICAL_SLOW store ends
		 * in this shim, so this is the one place a guest-map-translated write into physical
		 * `low` can be seen landing on a frame that flat code owns as another page.
		 * Aperture writes (framebuffer) are not RAM and are not reported. */
		ns_lmwo_hook_gdm(NS_LMWO_AGENT_PTE, g_lmwo_ea, token->pa, token->width, g_lmwo_pc);
	}
	store_scalar(host, token->width, order, value);
	return true;
}

struct CompositeStageContext {
	CompositeStageContext()
		: live(), cas_present(false), cas_pa(0), cas_expected(0),
		  cas_desired(0), staged_store(0) {}
	LiveContext live;
	bool cas_present;
	uint32_t cas_pa;
	uint32_t cas_expected;
	uint32_t cas_desired;
	uint8_t staged_store;
};

static DataEndpointStatus composite_classify_endpoint(
	void *opaque, uint32_t pa, uint8_t width, bool write_access,
	DataEndpointToken *out_token)
{
	CompositeStageContext *stage = static_cast<CompositeStageContext *>(opaque);
	if (!stage)
		return DataEndpointStatus::Failure;
	const DataEndpointStatus status = live_classify_endpoint(
		&stage->live, pa, width, write_access, out_token);
	if (status != DataEndpointStatus::Resolved || !out_token)
		return status;
	/* Trapped MMIO is never a composite endpoint: a multi-byte string/copy would
	 * have to issue several device transactions with no way to unwind the ones
	 * already seen by the device. */
	if (out_token->kind == DataEndpointKind::Mmio)
		return DataEndpointStatus::Unsupported;
	/* #1620/#1653/#1704: an ATTESTED host-backed aperture is always a composite
	 * READ endpoint, and a composite WRITE endpoint only under the separate
	 * default-off NS_M18_COMPOSITE_APERTURE_WRITES gate.
	 *
	 * WHY (technical). guest_data_mmu_execute_composite_live commits in phases:
	 * prepare every byte with staging shims, revalidate, commit the coalesced
	 * R/C PTE CAS (after which `side_effect_started` makes every later failure
	 * Fatal), revalidate again, and only then -- `if (request.kind ==
	 * AccessKind::DataWrite)` -- run the byte-store loop. That store loop resolves
	 * each byte with ram_extent_for_span(), which an aperture PA is by
	 * construction not inside, so an admitted aperture WRITE would reach a
	 * guaranteed BackendFailure *after* the R/C bits had already been published to
	 * the guest's PTE: exactly the "reject becomes a Fatal after the R/C side
	 * effect" this gate was written to avoid. A READ never enters that loop; its
	 * bytes are gathered during prepare by composite_read_endpoint ->
	 * live_read_endpoint, which has carried the attested-aperture branch since T8,
	 * and the only side effect it commits is the Referenced-bit CAS on the PTE
	 * word in HTAB RAM -- an address whose backing has nothing to do with the
	 * endpoint's kind.
	 * #1704 removes that guarantee rather than living with it: the executor now
	 * resolves every byte's destination -- through the attested aperture host
	 * pointer for an aperture endpoint, through ram_extent_for_span() otherwise --
	 * BEFORE the R/C CAS loop, and rejects the whole span cleanly if any byte does
	 * not resolve. With the #1704 gate on, an admitted aperture write is therefore
	 * no more able to fail after the side effect than an ordinary RAM write is.
	 * With that gate off the endpoint is refused here, exactly as before.
	 * WHY (plain). A 16-byte vector load from the framebuffer (ROM BlockMove and
	 * AltiVec QuickDraw blits are lvx/stvx loops) used to abort the emulator; #1690
	 * made it read the pixels. #1704 is the matching store: `stvx` into the same
	 * framebuffer, which aborted the emulator as the desktop drew (4/4).
	 *
	 * WHAT THIS DOES NOT ESTABLISH. It is backing, not translation: the PTE/BAT
	 * walk, protection and R/C handling are unchanged, and nothing here says the
	 * guest SHOULD be blitting there. It does not widen ATTESTATION: an
	 * unattested aperture, an edge-straddling span and trapped MMIO stay refused,
	 * because this branch only ever sees a token live_classify_endpoint already
	 * stamped with kHostApertureIdentity via an attested MMIOApertureHostSpan.
	 * A post-CAS revalidation failure is still Fatal -- but that hazard is
	 * identical for an ordinary RAM endpoint and is not introduced here.
	 *
	 * The refusal MUST live in classification, not in composite_stage_write:
	 * guest_data_mmu_execute_untrusted turns a false from write_endpoint into
	 * DataTransactionStatus::Fatal, so refusing there would produce the very
	 * FATAL we are removing. Unsupported here becomes a plain Rejected. */
	if (write_access && !composite_aperture_write_gate_on() &&
	    (out_token->identity & ~UINT64_C(0xffffffff)) == kHostApertureIdentity)
		return DataEndpointStatus::Unsupported;
	return status;
}

static DataArchStateRevalidation composite_arch_state_current(
	void *opaque, const paged_mmu_arch_state_t *expected)
{
	CompositeStageContext *stage = static_cast<CompositeStageContext *>(opaque);
	return stage ? live_arch_state_current(&stage->live, expected)
	             : DataArchStateRevalidation::Failure;
}

static DataEndpointRevalidation composite_endpoint_current(
	void *opaque, const DataEndpointToken *token)
{
	CompositeStageContext *stage = static_cast<CompositeStageContext *>(opaque);
	return stage ? live_endpoint_current(&stage->live, token)
	             : DataEndpointRevalidation::Failure;
}

static DataPteCasStatus composite_stage_pte1(
	void *opaque, uint32_t pa, uint32_t expected, uint32_t desired,
	uint32_t *out_observed)
{
	CompositeStageContext *stage = static_cast<CompositeStageContext *>(opaque);
	if (!stage || !out_observed || (stage->cas_present && stage->cas_pa != pa))
		return DataPteCasStatus::Failure;
	stage->cas_present = true;
	stage->cas_pa = pa;
	stage->cas_expected = expected;
	stage->cas_desired = desired;
	*out_observed = expected;
	return DataPteCasStatus::Exchanged;
}

static bool composite_read_endpoint(void *opaque,
	                                const DataEndpointToken *token,
	                                GuestByteOrder order, uint64_t *out_value)
{
	CompositeStageContext *stage = static_cast<CompositeStageContext *>(opaque);
	return stage && token && token->kind != DataEndpointKind::Mmio &&
	       live_read_endpoint(&stage->live, token, order, out_value);
}

static bool composite_stage_write(void *opaque,
	                              const DataEndpointToken *token,
	                              GuestByteOrder, uint64_t value)
{
	CompositeStageContext *stage = static_cast<CompositeStageContext *>(opaque);
	if (!stage || !token || token->kind != DataEndpointKind::Ram ||
	    token->width != 1 ||
	    live_endpoint_current(&stage->live, token) !=
	        DataEndpointRevalidation::Same)
		return false;
	stage->staged_store = static_cast<uint8_t>(value);
	return true;
}

/* #1704: the ONE place that turns a staged composite byte's endpoint into the
 * host address its commit will write. Both callers in
 * guest_data_mmu_execute_composite_live use it -- the pre-flight pass that runs
 * BEFORE any R/C side effect, and the commit pass -- so "can this byte be
 * stored?" is decided by identical code in both, which is what makes the
 * pre-flight a real guarantee rather than an approximation of one.
 *
 * WHY (technical). An attested aperture PA is outside every registered RAM
 * extent by construction, so ram_extent_for_span() alone can only ever fail on
 * it; that failure was #1704's BackingUnsupported. Here an aperture-identity
 * token resolves through MMIOApertureHostSpan instead, and the resolved aperture
 * index must still equal the one baked into the token -- the same equality
 * live_endpoint_current enforces, so a re-registered aperture cannot be written
 * through a stale token.
 * WHY (plain). The framebuffer is ordinary host memory; write the pixels there
 * rather than killing the emulator.
 *
 * WHAT IT DOES NOT ESTABLISH. Returning true says the destination is host-backed
 * and currently attested. It says nothing about whether the guest's translation
 * should have landed there, and it is NOT a permission or revalidation check --
 * the caller must still have revalidated the endpoint. */
static bool composite_store_host(const DataEndpointToken &token,
	                             uint8_t **out_host)
{
	if (token.kind != DataEndpointKind::Ram)
		return false;
	if ((token.identity & ~UINT64_C(0xffffffff)) == kHostApertureIdentity) {
		if (!composite_aperture_write_gate_on())
			return false;
		int ap = -1;
		return host_aperture_span(token.pa, 1, out_host, &ap) &&
		       token.identity ==
		           (kHostApertureIdentity | static_cast<uint32_t>(ap));
	}
	return ram_extent_for_span(token.pa, 1, out_host) >= 0;
}

static DataTransactionResult failure_result(const DataAccessRequest &request,
	                                         DataRejectCause cause,
	                                         DataTransactionStatus status)
{
	DataTransactionResult result;
	result.status = status;
	result.reject = cause;
	result.dar = request.source.bits();
	result.store_fault = request.kind == AccessKind::DataWrite;
	if (request.source.well_formed_claim())
		result.witness = TranslationWitness::unresolved(request.source);
	return result;
}

static DataTransactionResult fatal_result(const DataAccessRequest &request,
	                                       DataRejectCause cause)
{
	return failure_result(request, cause, DataTransactionStatus::Fatal);
}

static DataTransactionResult rejected_result(const DataAccessRequest &request,
	                                          DataRejectCause cause)
{
	return failure_result(request, cause, DataTransactionStatus::Rejected);
}

static uint32_t candidate_pteg_base(
	const TranslationEvidenceCandidate &candidate, bool secondary)
{
	const uint32_t vsid = candidate.common.relevant_sr & 0x00ffffffu;
	const uint32_t page_index = (candidate.common.logical_ea >> 12) & 0xffffu;
	const uint32_t htaborg = candidate.common.sdr1 & 0xffff0000u;
	const uint32_t htabmask = candidate.common.sdr1 & 0x1ffu;
	uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	if (secondary)
		hash = (~hash) & 0x7ffffu;
	return (htaborg & 0xfe000000u)
	     | ((((htaborg & 0x01ff0000u) >> 16) |
	         ((hash >> 10) & htabmask)) << 16)
	     | ((hash & 0x3ffu) << 6);
}

static bool candidate_pte_location(
	const TranslationEvidenceCandidate &candidate, bool *out_secondary,
	uint8_t *out_slot)
{
	if (!out_secondary || !out_slot)
		return false;
	unsigned matches = 0;
	for (unsigned secondary = 0; secondary < 2; ++secondary) {
		const uint32_t base = candidate_pteg_base(candidate, secondary != 0);
		if (candidate.pte.pte0_address < base)
			continue;
		const uint32_t offset = candidate.pte.pte0_address - base;
		if (offset < 64u && (offset & 7u) == 0) {
			*out_secondary = secondary != 0;
			*out_slot = static_cast<uint8_t>(offset >> 3);
			++matches;
		}
	}
	return matches == 1;
}

static DataRejectCause final_walk_problem(
	const TranslationEvidenceCandidate &candidate,
	const paged_mmu_arch_state_t &snapshot)
{
	paged_mmu_data_walk_t walk;
	const paged_mmu_data_walk_status_t status = paged_mmu_walk_data(
		&snapshot, candidate.common.logical_ea,
		candidate.common.kind == AccessKind::DataWrite,
		live_read_phys_be32, 0, &walk);
	if (status == PAGED_MMU_DATA_BACKEND_FAILURE)
		return DataRejectCause::BackendFailure;
	paged_mmu_data_walk_status_t expected = PAGED_MMU_DATA_INVALID_ARGUMENT;
	switch (candidate.route) {
	case TranslationRoute::RealModeIdentity:
		expected = PAGED_MMU_DATA_RESOLVED_REAL;
		break;
	case TranslationRoute::Bat:
		expected = PAGED_MMU_DATA_RESOLVED_BAT;
		break;
	case TranslationRoute::Pte:
		expected = PAGED_MMU_DATA_RESOLVED_PTE;
		break;
	case TranslationRoute::Unresolved:
		return DataRejectCause::EvidenceInvalid;
	}
	if (status != expected || walk.ea != candidate.common.logical_ea ||
	    walk.pa != candidate.common.resolved_pa ||
	    walk.relevant_sr != candidate.common.relevant_sr)
		return DataRejectCause::RouteChanged;
	if (candidate.route == TranslationRoute::RealModeIdentity)
		return walk.pa == walk.ea ? DataRejectCause::None
		                          : DataRejectCause::RouteChanged;
	if (candidate.route == TranslationRoute::Bat) {
		return candidate.bat.present && walk.bat_pair == candidate.bat.pair &&
		       walk.bat_upper == candidate.bat.upper &&
		       walk.bat_lower == candidate.bat.lower &&
		       walk.pp == static_cast<uint8_t>(candidate.bat.lower & 3u)
			? DataRejectCause::None : DataRejectCause::RouteChanged;
	}

	bool expected_secondary = false;
	uint8_t expected_slot = 0xffu;
	if (!candidate_pte_location(candidate, &expected_secondary, &expected_slot))
		return DataRejectCause::EvidenceInvalid;
	/* The exact PTE0 address closes both PTEG selection and slot identity. Keep
	 * the explicit decoded comparisons so primary/secondary precedence cannot
	 * disappear behind an address-only assumption in a later refactor. */
	if (walk.pte_secondary != expected_secondary ||
	    walk.pte_slot != expected_slot ||
	    walk.pte0_address != candidate.pte.pte0_address ||
	    walk.pte1_address != candidate.pte.pte1_address)
		return DataRejectCause::RouteChanged;
	const bool problem_state = (candidate.common.msr & 0x4000u) != 0;
	const uint8_t expected_key = static_cast<uint8_t>(problem_state
		? ((candidate.common.relevant_sr >> 29) & 1u)
		: ((candidate.common.relevant_sr >> 30) & 1u));
	if (walk.selected_key != expected_key ||
	    walk.pp != static_cast<uint8_t>(candidate.pte.pte1 & 3u))
		return DataRejectCause::RouteChanged;
	if (walk.pte0 != candidate.pte.pte0 ||
	    ((walk.pte1 ^ candidate.pte.pte1) & ~kPteRcMask) != 0)
		return DataRejectCause::PteChanged;
	const uint32_t expected_pte1 =
		candidate.pte.pte1 | candidate.pte.requested_rc_delta;
	const uint32_t required = candidate.common.kind == AccessKind::DataWrite
		? kPteRcMask : kPteReferenced;
	return walk.pte1 == expected_pte1 && (walk.pte1 & required) == required
		? DataRejectCause::None : DataRejectCause::PteChanged;
}

static DataRejectCause final_candidate_problem(
	const TranslationEvidenceCandidate &candidate, LiveContext &context)
{
	if (validate_translation_evidence_candidate(candidate) !=
	    WitnessValidation::StructurallyComplete)
		return DataRejectCause::EvidenceInvalid;
	const LivePairStatus pair_status = live_pair_current(context);
	if (pair_status != LivePairStatus::Same)
		return pair_status == LivePairStatus::Changed
			? DataRejectCause::SnapshotChanged
			: DataRejectCause::BackendFailure;
	if (candidate.common.mapping_generation !=
	        context.cpu_snapshot.state.mapping_generation ||
	    candidate.common.msr != context.cpu_snapshot.state.msr ||
	    candidate.common.sdr1 != context.cpu_snapshot.state.sdr1)
		return DataRejectCause::SnapshotChanged;
	if (live_endpoint_current(&context, &context.endpoint) !=
	    DataEndpointRevalidation::Same)
		return DataRejectCause::RouteChanged;
	return final_walk_problem(candidate, context.cpu_snapshot.state);
}

} // anonymous namespace

namespace internal {

bool guest_data_mmu_live_capture_writable_ram_span(
	uint32_t pa, uint32_t length,
	GuestDataMmuWritableRamSpanReceipt *out_receipt)
{
	if (!out_receipt)
		return false;
	*out_receipt = GuestDataMmuWritableRamSpanReceipt();
	uint8_t extent_identity = 0;
	if (!writable_ram_span_owner(pa, length, &extent_identity, 0))
		return false;
	const uint64_t seal = writable_span_seal(
		pa, length, extent_identity, g_geometry.generation);
	*out_receipt = GuestDataMmuWritableRamSpanReceipt(
		pa, length, extent_identity, g_geometry.generation, seal);
	return true;
}

bool guest_data_mmu_live_writable_ram_span_current(
	const GuestDataMmuWritableRamSpanReceipt *receipt)
{
	if (!receipt || receipt->length_ == 0 || receipt->extent_identity_ == 0 ||
	    receipt->geometry_generation_ == 0 ||
	    receipt->seal_ != writable_span_seal(
	        receipt->pa_, receipt->length_, receipt->extent_identity_,
	        receipt->geometry_generation_) ||
	    !g_geometry.configured || g_geometry.poisoned ||
	    receipt->geometry_generation_ != g_geometry.generation)
		return false;
	uint8_t current_identity = 0;
	return writable_ram_span_owner(
	           receipt->pa_, receipt->length_, &current_identity, 0) &&
	       current_identity == receipt->extent_identity_;
}

bool guest_data_mmu_live_capture_be32_ram_word(
	uint32_t pa, GuestDataMmuBe32RamWordReceipt *out_receipt)
{
	if (!out_receipt)
		return false;
	*out_receipt = GuestDataMmuBe32RamWordReceipt();
	if ((pa & 3u) != 0)
		return false;
	if (span_once_enabled_impl()) {
		/* ONE ownership query.  It yields both the extent identity the span
		 * receipt is built from and the host pointer the word is read through,
		 * so the two identity comparisons the unfolded form performs against
		 * re-derived answers are tautologies here (same span, no intervening
		 * geometry or registry operation).  The freshness evidence a caller
		 * relies on is the SEPARATE be32_ram_word_current call, not these. */
		uint8_t once_identity = 0;
		uint8_t *once_host = 0;
		if (!writable_ram_span_owner(pa, 4, &once_identity, &once_host))
			return false;
		const uint64_t once_span_seal =
			writable_span_seal(pa, 4, once_identity, g_geometry.generation);
		const GuestDataMmuWritableRamSpanReceipt once_span(
			pa, 4, once_identity, g_geometry.generation, once_span_seal);
		/* The non-query half of writable_ram_span_current, verbatim. */
		if (once_span.length_ == 0 || once_span.extent_identity_ == 0 ||
		    once_span.geometry_generation_ == 0 ||
		    once_span.seal_ != writable_span_seal(
		        once_span.pa_, once_span.length_, once_span.extent_identity_,
		        once_span.geometry_generation_) ||
		    !g_geometry.configured || g_geometry.poisoned ||
		    once_span.geometry_generation_ != g_geometry.generation)
			return false;
		const uint32_t once_value = load_be32_bytes(once_host);
		*out_receipt = GuestDataMmuBe32RamWordReceipt(
			pa, once_value, once_span,
			be32_word_seal(pa, once_value, once_span.seal_));
		return true;
	}
	GuestDataMmuWritableRamSpanReceipt span;
	if (!guest_data_mmu_live_capture_writable_ram_span(pa, 4, &span))
		return false;
	uint8_t current_identity = 0;
	uint8_t *host = 0;
	if (!writable_ram_span_owner(pa, 4, &current_identity, &host) ||
	    current_identity != span.extent_identity_ ||
	    !guest_data_mmu_live_writable_ram_span_current(&span))
		return false;
	const uint32_t value = load_be32_bytes(host);
	const uint64_t seal = be32_word_seal(pa, value, span.seal_);
	*out_receipt = GuestDataMmuBe32RamWordReceipt(pa, value, span, seal);
	return true;
}

bool guest_data_mmu_live_be32_ram_word_current(
	const GuestDataMmuBe32RamWordReceipt *receipt)
{
	if (!receipt || (receipt->pa_ & 3u) != 0 ||
	    receipt->pa_ != receipt->span_.pa_ || receipt->span_.length_ != 4 ||
	    receipt->seal_ != be32_word_seal(
	        receipt->pa_, receipt->value_, receipt->span_.seal_))
		return false;
	if (span_once_enabled_impl()) {
		/* writable_ram_span_current(&span) followed by an identical
		 * writable_ram_span_owner(pa,4,...) asks the registry the same question
		 * twice in a row.  Keep its non-query half verbatim, ask once. */
		const GuestDataMmuWritableRamSpanReceipt &once_span = receipt->span_;
		if (once_span.length_ == 0 || once_span.extent_identity_ == 0 ||
		    once_span.geometry_generation_ == 0 ||
		    once_span.seal_ != writable_span_seal(
		        once_span.pa_, once_span.length_, once_span.extent_identity_,
		        once_span.geometry_generation_) ||
		    !g_geometry.configured || g_geometry.poisoned ||
		    once_span.geometry_generation_ != g_geometry.generation)
			return false;
		uint8_t once_identity = 0;
		uint8_t *once_host = 0;
		return writable_ram_span_owner(receipt->pa_, 4, &once_identity,
		                               &once_host) &&
		       once_identity == once_span.extent_identity_ &&
		       load_be32_bytes(once_host) == receipt->value_;
	}
	if (!guest_data_mmu_live_writable_ram_span_current(&receipt->span_))
		return false;
	uint8_t current_identity = 0;
	uint8_t *host = 0;
	return writable_ram_span_owner(
	           receipt->pa_, 4, &current_identity, &host) &&
	       current_identity == receipt->span_.extent_identity_ &&
	       load_be32_bytes(host) == receipt->value_;
}

bool guest_data_mmu_live_read_be32_ram_word_now(uint32_t pa,
	uint32_t *out_value)
{
	if (!out_value || (pa & 3u) != 0 || g_geometry.generation == 0)
		return false;
	uint8_t *host = 0;
	/* The IJIT callback validates ownership and bytes entirely within this
	 * call; the walker consumes the returned value afterward. Registry and
	 * geometry updates are CPU-thread-only, so one full RAM owner query still
	 * excludes trapped MMIO and apertures for both byte loads. Generation zero
	 * must refuse just as the legacy receipt does after counter wrap. Never
	 * retain this pointer or use this narrow operation for a receipt that must
	 * survive another call. */
	if (!writable_ram_span_owner(pa, 4, 0, &host))
		return false;
	/* Volatile forces two observations even under -O2/LTO. Their comparison
	 * detects a change sampled here, not every change in the legacy receipt's
	 * wider window and not an atomic snapshot of concurrent DMA writes. */
	volatile const uint8_t *fresh = host;
	const uint32_t value = load_be32_bytes_volatile(fresh);
	const uint32_t current = load_be32_bytes_volatile(fresh);
	if (current != value)
		return false;
	*out_value = value;
	return true;
}

GuestDataMmuMemorySpanStatus guest_data_mmu_live_capture_readable_memory_span(
	uint32_t pa, uint32_t length,
	GuestDataMmuReadableMemorySpanReceipt *out_receipt)
{
	if (!out_receipt)
		return GuestDataMmuMemorySpanStatus::Failure;
	*out_receipt = GuestDataMmuReadableMemorySpanReceipt();
	if (!g_geometry.configured || g_geometry.poisoned)
		return GuestDataMmuMemorySpanStatus::Failure;
	if (length > kGuestDataMmuWritableRamSpanMax ||
	    !physical_span_valid(pa, length))
		return GuestDataMmuMemorySpanStatus::Failure;
	if (span_hits_trapped_mmio(pa, length, kSiteReadableMemorySpan) ||
	    span_hits_mmio_aperture(pa, length))
		return GuestDataMmuMemorySpanStatus::Unsupported;

	GuestDataMmuMemoryKind kind = GuestDataMmuMemoryKind::Invalid;
	uint8_t extent_identity = 0;
	const int ram_index = ram_extent_for_span(pa, length, 0);
	if (ram_index >= 0) {
		kind = GuestDataMmuMemoryKind::Ram;
		extent_identity = static_cast<uint8_t>(ram_index + 1);
	} else if (rom_span(pa, length, 0)) {
		kind = GuestDataMmuMemoryKind::Rom;
		extent_identity = 1;
	} else {
		return GuestDataMmuMemorySpanStatus::Unsupported;
	}
	const uint64_t seal = readable_memory_span_seal(
		pa, length, kind, extent_identity, g_geometry.generation);
	*out_receipt = GuestDataMmuReadableMemorySpanReceipt(
		pa, length, kind, extent_identity, g_geometry.generation, seal);
	return GuestDataMmuMemorySpanStatus::Resolved;
}

bool guest_data_mmu_live_readable_memory_span_current(
	const GuestDataMmuReadableMemorySpanReceipt *receipt)
{
	if (!receipt || receipt->length_ == 0 || receipt->extent_identity_ == 0 ||
	    receipt->kind_ == GuestDataMmuMemoryKind::Invalid ||
	    receipt->geometry_generation_ == 0 ||
	    receipt->seal_ != readable_memory_span_seal(
	        receipt->pa_, receipt->length_, receipt->kind_,
	        receipt->extent_identity_, receipt->geometry_generation_) ||
	    !g_geometry.configured || g_geometry.poisoned ||
	    receipt->geometry_generation_ != g_geometry.generation ||
	    span_hits_trapped_mmio(receipt->pa_, receipt->length_,
	                           kSiteReadableMemorySpanCurrent) ||
	    span_hits_mmio_aperture(receipt->pa_, receipt->length_))
		return false;
	if (receipt->kind_ == GuestDataMmuMemoryKind::Ram) {
		const int index = ram_extent_for_span(
			receipt->pa_, receipt->length_, 0);
		return index >= 0 &&
		       receipt->extent_identity_ == static_cast<uint8_t>(index + 1);
	}
	return receipt->kind_ == GuestDataMmuMemoryKind::Rom &&
	       receipt->extent_identity_ == 1 &&
	       rom_span(receipt->pa_, receipt->length_, 0);
}

bool guest_data_mmu_live_read_be32_memory_span(
	const GuestDataMmuReadableMemorySpanReceipt *receipt,
	uint32_t *out_value)
{
	if (!out_value || !receipt || receipt->length_ != 4 ||
	    (receipt->pa_ & 3u) != 0 ||
	    !guest_data_mmu_live_readable_memory_span_current(receipt))
		return false;
	uint8_t *host = 0;
	if (receipt->kind_ == GuestDataMmuMemoryKind::Ram) {
		const int index = ram_extent_for_span(receipt->pa_, 4, &host);
		if (index < 0 ||
		    receipt->extent_identity_ != static_cast<uint8_t>(index + 1))
			return false;
	} else if (receipt->kind_ == GuestDataMmuMemoryKind::Rom) {
		if (!rom_span(receipt->pa_, 4, &host))
			return false;
	} else {
		return false;
	}
	*out_value = load_be32_bytes(host);
	return true;
}

bool guest_data_mmu_live_verify_readable_span_words(
	const GuestDataMmuReadableMemorySpanReceipt *receipt,
	const uint32_t *expected_opcodes,
	uint32_t count)
{
	if (!receipt || !expected_opcodes || count == 0 ||
	    (receipt->pa_ & 3u) != 0 ||
	    count > (kGuestDataMmuWritableRamSpanMax / 4u) ||
	    receipt->length_ != count * 4u ||
	    !guest_data_mmu_live_readable_memory_span_current(receipt))
		return false;

	uint8_t *host = 0;
	if (receipt->kind_ == GuestDataMmuMemoryKind::Ram) {
		const int index = ram_extent_for_span(receipt->pa_, receipt->length_, &host);
		if (index < 0 ||
		    receipt->extent_identity_ != static_cast<uint8_t>(index + 1))
			return false;
	} else if (receipt->kind_ == GuestDataMmuMemoryKind::Rom) {
		if (!rom_span(receipt->pa_, receipt->length_, &host))
			return false;
	} else {
		return false;
	}

	for (uint32_t i = 0; i < count; ++i) {
		const uint32_t opcode = load_be32_bytes(host + i * 4u);
		if (opcode != expected_opcodes[i])
			return false;
	}

	return guest_data_mmu_live_readable_memory_span_current(receipt);
}

bool guest_data_mmu_live_span_once_enabled(void)
{
	return span_once_enabled_impl();
}

uint64_t guest_data_mmu_live_span_query_count(void)
{
	return g_gdm_span_query_count;
}

GuestDataMmuBe32RamCasStatus guest_data_mmu_live_compare_exchange_be32_ram_word(
	uint32_t pa, uint32_t expected, uint32_t desired,
	uint32_t *out_observed)
{
	uint8_t *bytes = 0;
	if (!out_observed || (pa & 3u) != 0 ||
	    span_hits_trapped_mmio(pa, 4, kSiteRamCasWord) ||
	    span_hits_mmio_aperture(pa, 4) ||
	    ram_extent_for_span(pa, 4, &bytes) < 0 ||
	    (reinterpret_cast<uintptr_t>(bytes) & 3u) != 0)
		return GuestDataMmuBe32RamCasStatus::Failure;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	uint32_t raw_expected = __builtin_bswap32(expected);
	const uint32_t raw_desired = __builtin_bswap32(desired);
#else
	uint32_t raw_expected = expected;
	const uint32_t raw_desired = desired;
#endif
	const bool exchanged = __atomic_compare_exchange_n(
		reinterpret_cast<uint32_t *>(bytes), &raw_expected, raw_desired, false,
		__ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	*out_observed = __builtin_bswap32(raw_expected);
#else
	*out_observed = raw_expected;
#endif
	return exchanged ? GuestDataMmuBe32RamCasStatus::Exchanged
	                 : GuestDataMmuBe32RamCasStatus::Mismatch;
}

bool guest_data_mmu_live_register_geometry(
	const GuestDataMmuPhysicalGeometry &geometry)
{
	if (g_geometry.configured || g_geometry.poisoned ||
	    !geometry_valid(geometry)) {
		g_geometry.configured = false;
		g_geometry.poisoned = true;
		++g_geometry.generation;
		publish_xlate_leaf_geo();
		return false;
	}
	g_geometry.geometry = geometry;
	g_geometry.configured = true;
	++g_geometry.generation;
	publish_xlate_leaf_geo();
	return true;
}

void guest_data_mmu_live_reset_geometry(void)
{
	g_geometry.configured = false;
	g_geometry.poisoned = false;
	g_geometry.geometry = GuestDataMmuPhysicalGeometry();
	++g_geometry.generation;
	publish_xlate_leaf_geo();
}

} // namespace internal

DataTransactionResult guest_data_mmu_execute_live(
	const DataAccessRequest &request)
{
	if (!g_geometry.configured || g_geometry.poisoned)
		return rejected_result(request, DataRejectCause::BackendFailure);
	LiveContext context;
	const LivePairStatus pair_status = capture_live_pair(
		&context.cpu_snapshot, &context.pml_snapshot);
	if (pair_status == LivePairStatus::Failure)
		return rejected_result(request, DataRejectCause::BackendFailure);
	if (pair_status == LivePairStatus::Changed)
		return rejected_result(request, DataRejectCause::SnapshotChanged);
	g_lmwo_ea = request.source.bits();   /* #1959: see ns_lmwo_hook_gdm above */
	g_lmwo_pc = request.fault_pc;
	context.fault_pc = request.fault_pc;
	GuestDataMmuBackend backend;
	backend.opaque = &context;
	backend.read_phys_be32 = live_read_phys_be32;
	backend.arch_state_still_current = live_arch_state_current;
	backend.classify_endpoint = live_classify_endpoint;
	backend.endpoint_still_current = live_endpoint_current;
	backend.compare_exchange_pte1_be32 = live_compare_exchange_pte1_be32;
	backend.read_endpoint = live_read_endpoint;
	backend.write_endpoint = live_write_endpoint;

	DataTransactionResult result = guest_data_mmu_execute_untrusted(
		request, context.cpu_snapshot.state, backend);
	if (result.status == DataTransactionStatus::Completed) {
		/* The endpoint operation has already happened. Any loss of authority now
		 * is fatal, never a retryable reject that could duplicate a store or MMIO
		 * side effect. Only this final live closure may mint a resolved witness. */
		if (!result.candidate_present)
			return fatal_result(request, DataRejectCause::EvidenceInvalid);
		const DataRejectCause final_problem =
			final_candidate_problem(result.candidate, context);
		if (final_problem != DataRejectCause::None)
			return fatal_result(request, final_problem);
		result.witness = TranslationWitness(result.candidate,
		                                    WitnessState::Resolved);
		if (!result.witness.authenticated())
			return fatal_result(request, DataRejectCause::EvidenceInvalid);
	} else if (result.status == DataTransactionStatus::ArchitecturalFault) {
		/* A PTE protection fault may already have set R. Do not report an
		 * architectural fault if its register snapshot ceased to be current. */
		const LivePairStatus final_pair_status = live_pair_current(context);
		if (final_pair_status != LivePairStatus::Same)
			return fatal_result(request,
				final_pair_status == LivePairStatus::Changed
					? DataRejectCause::SnapshotChanged
					: DataRejectCause::BackendFailure);
		if (context.pte_mutated) {
			uint32_t final_pte1 = 0;
			if (!live_read_phys_be32(0, context.mutated_pte1_address,
			                         &final_pte1))
				return fatal_result(request, DataRejectCause::BackendFailure);
			if (final_pte1 != context.mutated_pte1_value)
				return fatal_result(request, DataRejectCause::PteChanged);
		}
	}
	return result;
}

admission::SpanEvaluation guest_data_mmu_live_evaluate_span(
	uint32_t ea, uint32_t width, VmDataAccessKind access)
{
	LiveContext context;
	if (!g_geometry.configured || g_geometry.poisoned ||
	    capture_live_pair(&context.cpu_snapshot, &context.pml_snapshot) != LivePairStatus::Same)
		return admission::evaluate_span(nullptr, ea, width, access, nullptr, nullptr);
	const admission::SpanEvaluation result = admission::evaluate_span(
		&context.cpu_snapshot.state, ea, width, access, live_read_phys_be32, nullptr);
	if (live_pair_current(context) != LivePairStatus::Same)
		return admission::evaluate_span(nullptr, ea, width, access, nullptr, nullptr);
	return result;
}

DataCompositeTransactionResult guest_data_mmu_execute_composite_live(
	const DataCompositeAccessRequest &request)
{
	DataCompositeTransactionResult out;
	const uint64_t end = static_cast<uint64_t>(request.source.bits()) +
	                     request.width;
	if (!request.source.well_formed_claim() ||
	    request.source.realm() != GuestRealm::Effective ||
	    request.source.encoding() != GuestEncoding::RealmNative ||
	    (request.kind != AccessKind::DataRead &&
	     request.kind != AccessKind::DataWrite) ||
	    !access_kind_matches(request.source.intent(), request.kind) ||
	    request.width == 0 || request.width > 32 ||
	    (!request.wrap_32bit && end > UINT64_C(0x100000000))) {
		out.status = DataTransactionStatus::Rejected;
		out.reject = (!request.wrap_32bit && end > UINT64_C(0x100000000))
			? DataRejectCause::AddressOverflow : DataRejectCause::InvalidClaim;
		return out;
	}
	if (!g_geometry.configured || g_geometry.poisoned) {
		out.status = DataTransactionStatus::Rejected;
		out.reject = DataRejectCause::BackendFailure;
		return out;
	}

	internal::GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	const LivePairStatus captured = capture_live_pair(&cpu, &pml);
	if (captured != LivePairStatus::Same) {
		out.status = DataTransactionStatus::Rejected;
		out.reject = captured == LivePairStatus::Changed
			? DataRejectCause::SnapshotChanged : DataRejectCause::BackendFailure;
		return out;
	}

	CompositeStageContext stages[32];
	DataTransactionResult prepared[32];
	for (uint8_t i = 0; i < request.width; ++i) {
		stages[i].live.cpu_snapshot = cpu;
		stages[i].live.pml_snapshot = pml;
		stages[i].live.fault_pc = request.fault_pc;
		GuestDataMmuBackend backend;
		backend.opaque = &stages[i];
		backend.read_phys_be32 = live_read_phys_be32;
		backend.arch_state_still_current = composite_arch_state_current;
		backend.classify_endpoint = composite_classify_endpoint;
		backend.endpoint_still_current = composite_endpoint_current;
		backend.compare_exchange_pte1_be32 = composite_stage_pte1;
		backend.read_endpoint = composite_read_endpoint;
		backend.write_endpoint = composite_stage_write;

		DataAccessRequest byte;
		byte.source = GuestAddress::claim_effective(
			static_cast<uint32_t>(request.source.bits() + i),
			request.kind == AccessKind::DataRead
				? AccessIntent::DataRead : AccessIntent::DataWrite);
		byte.kind = request.kind;
		byte.width = 1;
		byte.byte_order = GuestByteOrder::BigEndian;
		byte.fault_pc = request.fault_pc;
		byte.store_value = request.bytes[i];
		prepared[i] = guest_data_mmu_execute_untrusted(
			byte, cpu.state, backend);
		if (prepared[i].status == DataTransactionStatus::ArchitecturalFault) {
			out.status = DataTransactionStatus::ArchitecturalFault;
			out.fault_result = prepared[i];
			return out;
		}
		if (prepared[i].status != DataTransactionStatus::Completed) {
			out.status = prepared[i].status;
			out.reject = prepared[i].reject;
			return out;
		}
		if (!prepared[i].candidate_present ||
		    stages[i].live.endpoint.kind == DataEndpointKind::Mmio) {
			out.status = DataTransactionStatus::Rejected;
			out.reject = DataRejectCause::BackingUnsupported;
			return out;
		}
		out.bytes[i] = static_cast<uint8_t>(prepared[i].load_value);
	}

	/* All permissions and endpoints are now known. Revalidate the complete set
	 * before starting the first architectural side effect. */
	for (uint8_t i = 0; i < request.width; ++i) {
		if (live_pair_current(stages[i].live) != LivePairStatus::Same ||
		    live_endpoint_current(&stages[i].live,
		                          &stages[i].live.endpoint) !=
		        DataEndpointRevalidation::Same) {
			out.status = DataTransactionStatus::Rejected;
			out.reject = DataRejectCause::SnapshotChanged;
			return out;
		}
	}

	/* #1704 PRE-FLIGHT, the ordering defence. Everything below this point can
	 * publish R/C bits into the guest's PTE, after which a refusal is a Fatal with
	 * guest state already mutated -- strictly worse than a clean reject. So prove
	 * HERE, while nothing has happened yet, that every byte of a write has a
	 * resolvable host destination, using the same composite_store_host() the
	 * commit below uses. Before #1704 an admitted aperture write was GUARANTEED to
	 * fail in that commit loop; this is what makes admitting one safe.
	 *
	 * In plain terms: check the whole 16-byte vector store can land before
	 * touching anything, so we never half-do it and then abort.
	 *
	 * This does NOT prove the store will succeed: the endpoint is revalidated
	 * again after the CAS, and a geometry change between here and there is still
	 * Fatal -- exactly as it already was for registered RAM. It narrows a
	 * guaranteed post-side-effect failure to the same race everything else runs. */
	if (request.kind == AccessKind::DataWrite) {
		for (uint8_t i = 0; i < request.width; ++i) {
			uint8_t *host = 0;
			if (!composite_store_host(stages[i].live.endpoint, &host)) {
				out.status = DataTransactionStatus::Rejected;
				out.reject = DataRejectCause::BackingUnsupported;
				return out;
			}
		}
	}

	struct RcCommit { uint32_t pa, expected, desired; } rc[32];
	uint8_t rc_count = 0;
	for (uint8_t i = 0; i < request.width; ++i) {
		if (!stages[i].cas_present)
			continue;
		uint8_t j = 0;
		for (; j < rc_count; ++j) {
			if (rc[j].pa == stages[i].cas_pa) {
				rc[j].desired |= stages[i].cas_desired;
				break;
			}
		}
		if (j == rc_count) {
			rc[rc_count].pa = stages[i].cas_pa;
			rc[rc_count].expected = stages[i].cas_expected;
			rc[rc_count].desired = stages[i].cas_desired;
			++rc_count;
		}
	}
	bool side_effect_started = false;
	for (uint8_t i = 0; i < rc_count; ++i) {
		uint32_t observed = rc[i].expected;
		const internal::GuestDataMmuBe32RamCasStatus status =
			internal::guest_data_mmu_live_compare_exchange_be32_ram_word(
				rc[i].pa, rc[i].expected, rc[i].desired, &observed);
		if (status != internal::GuestDataMmuBe32RamCasStatus::Exchanged) {
			out.status = side_effect_started ? DataTransactionStatus::Fatal
			                                 : DataTransactionStatus::Rejected;
			out.reject = status == internal::GuestDataMmuBe32RamCasStatus::Mismatch
				? DataRejectCause::PteChanged : DataRejectCause::BackendFailure;
			return out;
		}
		side_effect_started = true;
	}

	for (uint8_t i = 0; i < request.width; ++i) {
		if (live_pair_current(stages[i].live) != LivePairStatus::Same ||
		    live_endpoint_current(&stages[i].live,
		                          &stages[i].live.endpoint) !=
		        DataEndpointRevalidation::Same) {
			out.status = side_effect_started ? DataTransactionStatus::Fatal
			                                 : DataTransactionStatus::Rejected;
			out.reject = DataRejectCause::SnapshotChanged;
			return out;
		}
	}

	if (request.kind == AccessKind::DataWrite) {
		/* All remaining operations are host byte stores on the sole CPU thread --
		 * registered RAM, or (#1704, gated) an attested host aperture. No guest or
		 * device callback can observe an intermediate byte.
		 *
		 * TWO PASSES ON PURPOSE (#1704). Resolve every destination first, store
		 * only once they all resolved. A single fused loop can store byte 0..7 and
		 * then take the Fatal branch on byte 8, leaving a half-written 16-byte
		 * vector in guest memory: silent corruption, which is strictly worse than
		 * the abort that follows. This pass should not fail at all -- the #1704
		 * pre-flight above resolved the same bytes with the same function before
		 * any side effect -- so reaching the Fatal here means geometry or
		 * attestation changed mid-transaction, which is Fatal for registered RAM
		 * too and is not a condition this gate introduces.
		 *
		 * Do NOT "simplify" this back into one loop, and do not move the aperture
		 * decision here: composite_classify_endpoint owns admission, because
		 * guest_data_mmu_execute_untrusted turns a refusal at the write shim into
		 * the very FATAL being removed. */
		uint8_t *dest[32];
		for (uint8_t i = 0; i < request.width; ++i) {
			dest[i] = 0;
			if (!composite_store_host(stages[i].live.endpoint, &dest[i])) {
				out.status = DataTransactionStatus::Fatal;
				out.reject = DataRejectCause::BackendFailure;
				return out;
			}
		}
		for (uint8_t i = 0; i < request.width; ++i) {
			const bool aperture =
				(stages[i].live.endpoint.identity & ~UINT64_C(0xffffffff)) ==
				kHostApertureIdentity;
			*dest[i] = request.bytes[i];
			/* #1959: composite RAM bytes never pass live_write_endpoint (see the count
			 * below), so the aliased-write observer is fed here, one byte at a time. */
			if (__builtin_expect(ns_lmwo_hook_gdm != 0, 0) && !aperture)
				ns_lmwo_hook_gdm(NS_LMWO_AGENT_PTE,
				                 static_cast<uint32_t>(request.source.bits() + i),
				                 stages[i].live.endpoint.pa, 1, request.fault_pc);
			/* Counted here, not in live_write_endpoint: a composite commits its
			 * bytes through this loop and never through that shim, so without this
			 * an admitted aperture composite write would report zero writes and
			 * look inert in the [DATA-TXN-HOST-APERTURE] SUMMARY. One per byte, so
			 * an admitted 16-byte vector store adds 16. */
			if (aperture)
				++g_host_aperture_writes;
		}
	}
	out.status = DataTransactionStatus::Completed;
	return out;
}

namespace {
/* #1151: observational entry evidence, deliberately separate from transactions.
 * Fixed storage, CPU-thread lifecycle confinement, and no reader injection.
 * Equality is sampled consistency, never atomic native-access authority. */
namespace copy_entry_observation {
typedef NativeCopyEntryDispositionStatus Status;
struct Capture {
	internal::GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	LiveGeometryState geometry;
	bool cpu_ok, pml_ok;
	Capture() : cpu(), pml(), geometry(), cpu_ok(false), pml_ok(false) {}
};
static Capture capture()
{
	Capture c;
	c.cpu_ok = internal::guest_data_mmu_live_capture_cpu_snapshot(&c.cpu);
	c.pml_ok = pml_live_try_arch_state(&c.pml) != 0;
	c.geometry = g_geometry;
	return c;
}
static bool extent_equal(const internal::GuestDataMmuPhysicalExtent &a,
	                     const internal::GuestDataMmuPhysicalExtent &b)
{
	return a.present == b.present && a.base == b.base && a.size == b.size && a.host_base == b.host_base;
}
static bool geometry_equal(const LiveGeometryState &a, const LiveGeometryState &b)
{
	return a.configured == b.configured && a.poisoned == b.poisoned &&
		a.generation == b.generation && a.geometry.ram_count == b.geometry.ram_count &&
		extent_equal(a.geometry.ram[0], b.geometry.ram[0]) &&
		extent_equal(a.geometry.ram[1], b.geometry.ram[1]) && extent_equal(a.geometry.rom, b.geometry.rom);
}
static bool capture_equal(const Capture &a, const Capture &b)
{
	return a.cpu_ok == b.cpu_ok && a.pml_ok == b.pml_ok &&
		arch_state_equal(a.cpu.state, b.cpu.state) && arch_state_equal(a.pml, b.pml) &&
		a.cpu.pc == b.cpu.pc && a.cpu.link_register == b.cpu.link_register &&
		a.cpu.gpr1 == b.cpu.gpr1 && a.cpu.sprg0 == b.cpu.sprg0 && a.cpu.sprg3 == b.cpu.sprg3 &&
		a.cpu.owner_cookie == b.cpu.owner_cookie && a.cpu.scope_serial == b.cpu.scope_serial &&
		geometry_equal(a.geometry, b.geometry);
}
static Status capture_status(const Capture &c, const NativeCopyEntryObservationRequest &r)
{
	if (!c.cpu_ok || !c.pml_ok || !c.geometry.configured || c.geometry.poisoned) return Status::Unavailable;
	if (!cpu_pml_register_parity(c.cpu.state, c.pml)) return Status::Incoherent;
	if (r.pc != c.cpu.pc || r.lr != c.cpu.link_register || r.r1 != c.cpu.gpr1 ||
	    r.sprg0 != c.cpu.sprg0 || r.sprg3 != c.cpu.sprg3) return Status::Changed;
	return Status::ObservedConsistent;
}
struct Record {
	char data[2048]; unsigned used; bool valid;
	Record() : data(), used(0), valid(true) {}
	void add(const char *fmt, ...) {
		if (!valid) return;
		va_list ap; va_start(ap, fmt);
		const int n = vsnprintf(data + used, sizeof(data) - used, fmt, ap); va_end(ap);
		if (n < 0 || static_cast<unsigned>(n) >= sizeof(data) - used) { valid = false; return; }
		used += static_cast<unsigned>(n);
	}
};
struct Writer {
	FILE *file; NativeCopyEntryObservationSummary &s; bool failed;
	Writer(FILE *f, NativeCopyEntryObservationSummary &summary) : file(f), s(summary), failed(false) {}
	bool emit(const Record &r, unsigned max, bool closure = false) {
		if (failed) return false;
		/* Reserve 1024 bytes for the adapter's bounded armed/refusal records,
		 * plus 2048 closure bytes. This enforces the whole-prefix 64 KiB cap. */
		if (!r.valid || r.used > max || s.emitted_bytes + r.used > (closure ? 64512u : 62464u)) {
			s.status = Status::OutputCap; return false;
		}
		if (!file) { s.status = Status::OutputFailure; failed = true; return false; }
		const size_t n = fwrite(r.data, 1, r.used, file); s.emitted_bytes += static_cast<unsigned>(n);
		const int flushed = fflush(file);
		if (n != r.used || ferror(file) || flushed != 0) {
			s.status = Status::OutputFailure; failed = true; return false;
		}
		++s.completed_records; return true;
	}
};
static void prefix(Record &r, const NativeCopyEntryObservationRequest &q, const char *phase)
{
	r.add("[NK-COPY-TYPED] %s nonce=%016llx serial=%016llx native_copy=NOT-YET-ENTERED ", phase,
		(unsigned long long)q.run_nonce, (unsigned long long)q.entry_serial);
}
static void arch_record(Record &r, const char *name, const paged_mmu_arch_state_t &a)
{
	r.add("%s=%08x,%08x,%016llx sr=", name, a.msr, a.sdr1, (unsigned long long)a.mapping_generation);
	for (unsigned i = 0; i < 16; ++i) r.add("%08x,", a.sr[i]);
	r.add(" bat="); for (unsigned i = 0; i < 16; ++i) r.add("%08x,", a.bat[i]); r.add(" ");
}
static void geometry_record(Record &r, const LiveGeometryState &g)
{
	r.add("geometry=%u,%u,%016llx,%02x ", g.configured, g.poisoned,
		(unsigned long long)g.generation, g.geometry.ram_count);
	for (unsigned i = 0; i < 3; ++i) {
		const internal::GuestDataMmuPhysicalExtent &e = i < 2 ? g.geometry.ram[i] : g.geometry.rom;
		r.add("extent%u=%u,%08x,%08x,%016llx ", i, e.present, e.base, e.size, (unsigned long long)e.host_base);
	}
}
static bool emit_capture(Writer &w, const NativeCopyEntryObservationRequest &q,
	                     const Capture &c, unsigned index, bool geometry_changed)
{
	Record r; prefix(r, q, "capture");
	r.add("index=%02x cpu_ok=%u pml_ok=%u pc=%08x lr=%08x r1=%08x sprg0=%08x sprg3=%08x owner=%016llx scope=%016llx ",
		index, c.cpu_ok, c.pml_ok, c.cpu.pc, c.cpu.link_register, c.cpu.gpr1, c.cpu.sprg0,
		c.cpu.sprg3, (unsigned long long)c.cpu.owner_cookie, (unsigned long long)c.cpu.scope_serial);
	arch_record(r, "cpu", c.cpu.state); arch_record(r, "pml", c.pml);
	if (geometry_changed) geometry_record(r, c.geometry);
	r.add("\n"); return w.emit(r, 2048);
}
struct Read { uint32_t pa, value; bool ok; Read() : pa(0), value(0), ok(false) {} };
struct Walk {
	paged_mmu_data_walk_t result; Read reads[17]; unsigned count;
	Walk() : result(), reads(), count(0) {}
};
struct Reader { Walk &walk; NativeCopyEntryObservationSummary &summary; };
static bool read_word(void *opaque, uint32_t pa, uint32_t *value)
{
	Reader &r = *static_cast<Reader *>(opaque);
	if (r.summary.attempted_reads >= 1024 || r.walk.count >= 17) {
		r.summary.status = Status::ReadCap; return false;
	}
	++r.summary.attempted_reads;
	Read &item = r.walk.reads[r.walk.count++]; item.pa = pa;
	item.ok = live_read_phys_be32(0, pa, &item.value);
	if (item.ok) *value = item.value;
	return item.ok;
}
static bool walk_equal(const Walk &a, const Walk &b)
{
	const paged_mmu_data_walk_t &x = a.result, &y = b.result;
	if (x.status != y.status || x.ea != y.ea || x.pa != y.pa || x.relevant_sr != y.relevant_sr ||
	    x.selected_key != y.selected_key || x.pp != y.pp || x.bat_pair != y.bat_pair ||
	    x.pte_slot != y.pte_slot || x.bat_upper != y.bat_upper || x.bat_lower != y.bat_lower ||
	    x.pte0_address != y.pte0_address || x.pte1_address != y.pte1_address ||
	    x.pte0 != y.pte0 || x.pte1 != y.pte1 || x.pte_secondary != y.pte_secondary || a.count != b.count) return false;
	for (unsigned i = 0; i < a.count; ++i)
		if (a.reads[i].pa != b.reads[i].pa || a.reads[i].ok != b.reads[i].ok ||
		    (a.reads[i].ok && a.reads[i].value != b.reads[i].value)) return false;
	return true;
}
static bool emit_walk(Writer &w, const NativeCopyEntryObservationRequest &q,
	                  const Walk &walk, unsigned pass, unsigned operand, uint64_t begin, uint64_t end)
{
	const paged_mmu_data_walk_t &v = walk.result;
	Record r; prefix(r, q, "walk");
	r.add("pass=%02x operand=%s range=%016llx,%016llx status=%02x ea=%08x pa=%08x sr=%08x key=%02x pp=%02x bat=%02x slot=%02x batu=%08x batl=%08x pte0a=%08x pte1a=%08x pte0=%08x pte1=%08x secondary=%u route_fields=STATUS-DEPENDENT reads=%02x:",
		pass, operand ? "WRITE" : "READ", (unsigned long long)begin, (unsigned long long)end,
		(unsigned)v.status, v.ea, v.pa, v.relevant_sr, v.selected_key, v.pp, v.bat_pair, v.pte_slot,
		v.bat_upper, v.bat_lower, v.pte0_address, v.pte1_address, v.pte0, v.pte1, v.pte_secondary, walk.count);
	for (unsigned i = 0; i < walk.count; ++i) {
		const Read &item = walk.reads[i]; r.add("%08x/%u/", item.pa, item.ok);
		if (item.ok) r.add("%08x,", item.value); else r.add("--------,");
	}
	r.add("\n"); return w.emit(r, 1536);
}
static bool active = false;
} // copy_entry_observation
} // anonymous namespace

NativeCopyEntryDispositionStatus guest_data_mmu_live_observe_copy_entry(
	const NativeCopyEntryObservationRequest &q, NativeCopyEntryObservationSummary *out, FILE *file)
{
	using namespace copy_entry_observation;
	NativeCopyEntryObservationSummary local;
	NativeCopyEntryObservationSummary &s = out ? *out : local; s = NativeCopyEntryObservationSummary();
	/* No lock: this provider's documented lifecycle excludes concurrency. The
	 * guard refuses accidental nested observation, not concurrent execution. */
	if (active) return s.status;
	active = true;
	Writer writer(file, s);
	const uint64_t ends[2] = {uint64_t(q.source) + q.length, uint64_t(q.destination) + q.length};
	const uint32_t starts[2] = {q.source, q.destination};
	const Capture first = capture();
	Record selection; prefix(selection, q, "selection");
	selection.add("pc=%08x opcode=%08x src=%08x dst=%08x len=%08x ends=%016llx,%016llx lr=%08x ctr=%08x r1=%08x r24=%08x sprg0=%08x sprg3=%08x authority=%u,%u,%u,%u operands=ADAPTER-CAPTURED cpu_ok=%u pml_ok=%u ",
		q.pc,q.opcode,q.source,q.destination,q.length,(unsigned long long)ends[0],(unsigned long long)ends[1],
		q.lr,q.ctr,q.r1,q.r24,q.sprg0,q.sprg3,q.shadow,q.arena,q.namespace_early_authority,q.canonical_authority,first.cpu_ok,first.pml_ok);
	geometry_record(selection, first.geometry); selection.add("\n");
	bool continuing = writer.emit(selection, 2048);
	if (continuing) continuing = emit_capture(writer,q,first,0,false);
	if (continuing) {
		s.status = capture_status(first,q);
		if (!q.length || ends[0] > UINT64_C(0x100000000) || ends[1] > UINT64_C(0x100000000)) s.status = Status::InvalidExtent;
		else for (unsigned i=0;i<2;++i)
			if (((ends[i]-1)>>12) - (starts[i]>>12) + 1 > 8) s.status = Status::PageCap;
		continuing = s.status == Status::ObservedConsistent;
	}
	Walk previous[16];
	for (unsigned pass = 0; continuing && pass < 2; ++pass) {
		Capture before = pass ? capture() : first;
		if (pass && !emit_capture(writer,q,before,2,!geometry_equal(first.geometry,before.geometry))) break;
		if (capture_status(before,q) != Status::ObservedConsistent || !capture_equal(first,before)) {
			s.status = Status::Changed; break;
		}
		paged_mmu_arch_state_t walker_state = before.cpu.state;
		walker_state.mapping_generation = before.pml.mapping_generation;
		unsigned index = 0;
		for (unsigned operand=0; continuing && operand<2; ++operand) {
			for (uint64_t begin=starts[operand]; continuing && begin<ends[operand];) {
				uint64_t end = (begin | UINT64_C(0xfff)) + 1; if (end > ends[operand]) end = ends[operand];
				Walk walk; Reader reader = {walk,s};
				paged_mmu_walk_data(&walker_state,static_cast<uint32_t>(begin),operand == 1,read_word,&reader,&walk.result);
				++s.walks;
				if (!emit_walk(writer,q,walk,pass,operand,begin,end)) { continuing=false; break; }
				if (s.status == Status::ReadCap) { continuing=false; break; }
				if (walk.result.status == PAGED_MMU_DATA_BACKEND_FAILURE || walk.result.status == PAGED_MMU_DATA_INVALID_ARGUMENT)
					s.status = Status::BackendFailure;
				if (pass && !walk_equal(previous[index],walk)) s.status = Status::Changed;
				if (!pass) previous[index] = walk;
				++index; begin=end;
			}
		}
		if (!continuing) break;
		++s.passes;
		const Capture after = capture();
		if (!emit_capture(writer,q,after,pass*2+1,!geometry_equal(first.geometry,after.geometry))) break;
		if (capture_status(after,q) != Status::ObservedConsistent || !capture_equal(first,after)) s.status = Status::Changed;
		/* Retain both bounded transcripts even for a reproducible backend failure;
		 * its repeated status can never turn it into an architectural miss. */
	}
	Record closure; prefix(closure,q,"closure");
	closure.add("status=%02x verdict=%s passes=%02x walks=%02x reads=%04x bytes_before=%08x records_before=%08x scope=ENTRY-ONLY no_guest_writes=1\n",
		(unsigned)s.status,s.status == Status::ObservedConsistent ? "OBSERVED-CONSISTENT" : "INCONCLUSIVE",
		s.passes,s.walks,s.attempted_reads,s.emitted_bytes,s.completed_records);
	writer.emit(closure,2048,true);
	active=false; return s.status;
}

NativeCopyEntryDispositionStatus guest_data_mmu_live_copy_call_snapshot(
    uint32_t source_ea, uint32_t destination_ea, unsigned size, CopyCallSnapshot *out)
{
    using namespace copy_entry_observation;
    if (!out) return Status::InvalidExtent;
    *out = CopyCallSnapshot();
    if (!size || size>848 || uint64_t(source_ea)+size>UINT64_C(0x100000000) ||
        uint64_t(destination_ea)+size>UINT64_C(0x100000000)) return Status::InvalidExtent;
    // The same CPU-thread-only contract as observe_copy_entry. No reader or
    // pre-resolved address can be injected through this public request API.
    if (active) return Status::Unavailable;
    active=true;
    struct Release { ~Release() { active=false; } } release;
    const Capture first=capture();
    if (!first.cpu_ok || !first.pml_ok || !first.geometry.configured ||
        first.geometry.poisoned || !first.cpu.owner_cookie || !first.cpu.scope_serial) return Status::Unavailable;
    if (!cpu_pml_register_parity(first.cpu.state,first.pml)) return Status::Incoherent;
    CopyCallSnapshot result;
    result.cpu=first.cpu.state; result.pml=first.pml;
    result.owner=first.cpu.owner_cookie; result.scope=first.cpu.scope_serial;
    result.geometry=first.geometry.generation; result.register_pc=first.cpu.pc;
    result.lr=first.cpu.link_register; result.r1=first.cpu.gpr1;
    result.sprg0=first.cpu.sprg0; result.sprg3=first.cpu.sprg3; result.size=size;
    Walk initial[4];
    for (unsigned pass=0;pass<2;++pass) {
        const Capture before=capture();
        if (!capture_equal(first, before)) return Status::Changed;
        paged_mmu_arch_state_t state=first.cpu.state;
        state.mapping_generation=first.pml.mapping_generation;
        unsigned index=0;
        for(unsigned operand=0;operand<2;++operand) {
            const uint32_t start=operand?destination_ea:source_ea;
            uint8_t *bytes=operand?result.destination:result.source;
            for(unsigned offset=0;offset<size;) {
                const uint32_t ea=start+offset;
                unsigned width=4096-(ea&4095u); if(width>size-offset) width=size-offset;
                Walk walk; NativeCopyEntryObservationSummary summary;
                Reader reader={walk,summary};
                // Both snapshots READ guest bytes. Destination write permission
                // and successful actual copy stores are deliberately not claimed.
                paged_mmu_walk_data(&state,ea,false,read_word,&reader,&walk.result);
                const auto status=walk.result.status;
                if (status!=PAGED_MMU_DATA_RESOLVED_REAL && status!=PAGED_MMU_DATA_RESOLVED_BAT &&
                    status!=PAGED_MMU_DATA_RESOLVED_PTE) return Status::BackendFailure;
                if(index>=4) return Status::PageCap;
                if(pass && !walk_equal(initial[index],walk)) return Status::Changed;
                if(!pass) { initial[index]=walk; result.walks[index]=walk.result; }
                uint8_t *host=0;
                if (span_hits_trapped_mmio(walk.result.pa,width,kSiteLiveReadPhysBe32) ||
                    span_hits_mmio_aperture(walk.result.pa,width) ||
                    ram_extent_for_span(walk.result.pa,width,&host)<0) return Status::BackendFailure;
                for(unsigned b=0;b<width;++b) {
                    const uint8_t value=host[b];
                    if(pass && bytes[offset+b]!=value) return Status::Changed;
                    if(!pass) bytes[offset+b]=value;
                }
                ++index; offset+=width;
            }
        }
        result.walk_count=index;
        if(!capture_equal(first,capture())) return Status::Changed;
    }
    *out=result;
    return Status::ObservedConsistent;
}

/* #1170 Task-1a: reuse the CPU snapshot and private read-only physical reader
 * for the bounded fingerprint described in guest_data_mmu_live.hpp. This is
 * independent evidence, not a transaction or a new physical-read route. */
ProposedAccessStatus guest_data_mmu_live_proposed_access(
	uint32_t ea, unsigned width, bool write, uint32_t proposed_msr,
	uintptr_t expected_owner)
{
	if (!width || width > 32 || uint64_t(ea) + width > UINT64_C(0x100000000))
		return ProposedAccessStatus::Invalid;
	LiveContext context;
	const LivePairStatus captured = capture_live_pair(&context.cpu_snapshot, &context.pml_snapshot);
	if (captured == LivePairStatus::Failure) return ProposedAccessStatus::Unavailable;
	if (captured != LivePairStatus::Same || !expected_owner ||
	    context.cpu_snapshot.owner_cookie != expected_owner)
		return ProposedAccessStatus::StateChanged;
	const uint64_t geometry_generation = g_geometry.generation;
	if (!g_geometry.configured || g_geometry.poisoned)
		return ProposedAccessStatus::UnsupportedBacking;
	/* PR belongs to the proposed guest continuation. Using handler MSR here
	 * falsely denies AREA even though its guest handler has cleared saved PR. */
	paged_mmu_arch_state_t proposed = context.cpu_snapshot.state;
	proposed.msr = proposed_msr;
	const admission::SpanEvaluation evaluation = admission::evaluate_span(
		&proposed, ea, width, write ? VM_DATA_WRITE : VM_DATA_READ,
		live_read_phys_be32, nullptr);
	if (live_pair_current(context) != LivePairStatus::Same ||
	    g_geometry.generation != geometry_generation)
		return ProposedAccessStatus::StateChanged;
	if (evaluation.status == admission::EvaluationStatus::ArchitecturalFault)
		return ProposedAccessStatus::Denied;
	if (evaluation.status != admission::EvaluationStatus::PermittedIdentity &&
	    evaluation.status != admission::EvaluationStatus::PermittedTranslation)
		return ProposedAccessStatus::Unavailable;
	for (unsigned i = 0; i < evaluation.range_count; ++i) {
		const auto &range = evaluation.ranges[i];
		if (ram_extent_for_span(range.walk.pa, range.width, nullptr) < 0 ||
		    span_hits_trapped_mmio(range.walk.pa, range.width, kSiteLiveClassifyEndpoint) ||
		    span_hits_mmio_aperture(range.walk.pa, range.width))
			return ProposedAccessStatus::UnsupportedBacking;
	}
	return live_pair_current(context) == LivePairStatus::Same &&
	       g_geometry.generation == geometry_generation
		? ProposedAccessStatus::Permitted : ProposedAccessStatus::StateChanged;
}

bool guest_data_mmu_live_capture_htab_pte_fingerprint(
	uint32_t guest_ea, bool write_access,
	HtabPteFingerprint *out_fingerprint)
{
	if (!out_fingerprint)
		return false;
	*out_fingerprint = HtabPteFingerprint();
	internal::GuestDataMmuCpuSnapshot cpu;
	if (!internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu))
		return false;
	paged_mmu_data_walk_t walk;
	memset(&walk, 0, sizeof(walk));
	walk.pte_slot = 0xffu;
	/* Status is intentionally not checked against a specific value here: a
	 * miss, a BAT resolve, and a real/direct-store route are all legitimate,
	 * successfully-captured fingerprints (paged_mmu_walk_data's own contract,
	 * paged_mmu.h) -- only PAGED_MMU_DATA_INVALID_ARGUMENT/BACKEND_FAILURE
	 * would indicate the walk itself could not run, and both still leave
	 * `walk` zero-initialized above, so the fingerprint remains well-defined
	 * (pte_slot==0xff, "no PTE identified") rather than reading uninitialized
	 * memory.
	 *
	 * BLOCK-verdict fix (independent architecture review, 2026-09-06): this
	 * used to set `valid = true` unconditionally, regardless of `status`. A
	 * caller who fed the same, backend-failed status into BOTH the "before"
	 * and "after" fingerprint of a retry would see valid==true on both sides,
	 * so guest_data_mmu_live_htab_pte_mapping_changed()'s `!before.valid ||
	 * !after.valid` fail-closed branch could never fire -- the one case this
	 * primitive exists to catch (the walk itself could not run) was silently
	 * indistinguishable from "walk succeeded, found nothing." `valid` must
	 * track whether the walk actually completed, not merely whether this
	 * function returned true (which only reports "the CPU snapshot needed to
	 * ATTEMPT a walk was available", see the `false` return above). */
	out_fingerprint->status = paged_mmu_walk_data(
		&cpu.state, guest_ea, write_access, live_read_phys_be32, 0, &walk);
	out_fingerprint->valid =
		out_fingerprint->status != PAGED_MMU_DATA_INVALID_ARGUMENT &&
		out_fingerprint->status != PAGED_MMU_DATA_BACKEND_FAILURE;
	out_fingerprint->pte0_address = walk.pte0_address;
	out_fingerprint->pte1_address = walk.pte1_address;
	out_fingerprint->pte0 = walk.pte0;
	out_fingerprint->pte1 = walk.pte1;
	out_fingerprint->pte_secondary = walk.pte_secondary;
	out_fingerprint->pte_slot = walk.pte_slot;
	return true;
}

FingerprintComparisonResult guest_data_mmu_live_htab_pte_mapping_changed(
	const HtabPteFingerprint &before, const HtabPteFingerprint &after)
{
	/* BLOCK-verdict fix (independent architecture review follow-up,
	 * 2026-09-06): an invalid fingerprint on either side means the
	 * comparison itself could not run -- this is categorically distinct from
	 * a real, verified Changed result and must be reported as such so a
	 * caller cannot collapse "I don't know" into "it's fine" (see this
	 * function's own declaration comment in guest_data_mmu_live.hpp, and
	 * ns_nk_copy_access.h's NsNkCopyAccessRetryRequiresStop(), the caller
	 * this distinction exists for). */
	if (!before.valid || !after.valid)
		return FingerprintComparisonResult::IndeterminateFailure;
	if (before.status != after.status)
		return FingerprintComparisonResult::Changed;
	const bool before_has_pte = before.pte_slot != 0xffu;
	const bool after_has_pte = after.pte_slot != 0xffu;
	if (before_has_pte != after_has_pte)
		return FingerprintComparisonResult::Changed;
	if (!before_has_pte)
		return FingerprintComparisonResult::Unchanged;
	if (before.pte0_address != after.pte0_address ||
	    before.pte1_address != after.pte1_address ||
	    before.pte0 != after.pte0 || before.pte1 != after.pte1 ||
	    before.pte_secondary != after.pte_secondary ||
	    before.pte_slot != after.pte_slot)
		return FingerprintComparisonResult::Changed;
	return FingerprintComparisonResult::Unchanged;
}

} // namespace nkdr
} // namespace newsheep

namespace newsheep {
namespace nkdr {
namespace internal {

void guest_data_mmu_live_host_aperture_report(void)
{
	if (s_host_aperture_gate == 1)
		host_aperture_report();
	else
		fprintf(stderr, "[DATA-TXN-HOST-APERTURE] SUMMARY gate=%s gate_source=%s\n",
		        s_host_aperture_gate == 0 ? "off" : "never-evaluated",
		        s_host_aperture_gate_source);
}

void guest_data_mmu_live_host_aperture_gate_for_test(int on)
{
	s_host_aperture_gate = on ? 1 : 0;
	s_host_aperture_gate_source = "test-hook";
	g_host_aperture_classified = g_host_aperture_reads = g_host_aperture_writes = 0;
}

/* #1704. Deliberately a SEPARATE hook from the T8 one above, and it does not
 * reset the counters: a test must be able to arm and disarm the composite-write
 * sub-gate underneath one armed T8 gate without losing the running totals, which
 * is how "the widening is inside the gate, not beside it" gets asserted. */
void guest_data_mmu_live_composite_aperture_write_gate_for_test(int on)
{
	s_composite_aperture_write_gate = on ? 1 : 0;
	s_composite_aperture_write_gate_source = "test-hook";
}

void guest_data_mmu_live_host_aperture_counts(uint64_t *classified,
                                              uint64_t *reads, uint64_t *writes)
{
	if (classified) *classified = g_host_aperture_classified;
	if (reads) *reads = g_host_aperture_reads;
	if (writes) *writes = g_host_aperture_writes;
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep

namespace newsheep { namespace core99 {

NativeGuard classify_native_live(uint32_t ea, uint32_t width, bool write,
                                uint32_t pc, uint32_t msr)
{
	using namespace nkdr;
	if (!native_aperture().active()) return NativeGuard::LegacyExcluded;
	// Bound full-instruction preflights (strings <=127, multiple <=128).
	// A wrap or unknown CPU realm is not a negative ownership certificate.
	if (!width || width > 1024u || uint64_t(ea) + width > (uint64_t(1) << 32) ||
	    !g_geometry.configured || g_geometry.poisoned)
		return NativeGuard::Refused;
	LiveContext context;
	const uint64_t generation = native_aperture().generation();
	const uint64_t geometry_generation = g_geometry.generation;
	if (capture_live_pair(&context.cpu_snapshot, &context.pml_snapshot) != LivePairStatus::Same ||
	    !context.cpu_snapshot.owner_cookie || !context.cpu_snapshot.scope_serial ||
	    context.cpu_snapshot.pc != pc || context.cpu_snapshot.state.msr != msr)
		return NativeGuard::Refused;
	bool canonical = native_aperture().intersects(ea, width);
	for (uint32_t done = 0; done < width;) {
		const uint32_t address = ea + done;
		const uint32_t page_remaining = 0x1000u - (address & 0xfffu);
		const uint32_t count = width - done < page_remaining ? width - done : page_remaining;
		paged_mmu_data_walk_t walk;
		const auto status = paged_mmu_walk_data(&context.cpu_snapshot.state,
			address, write, live_read_phys_be32, 0, &walk);
		switch (status) {
		case PAGED_MMU_DATA_RESOLVED_REAL:
		case PAGED_MMU_DATA_RESOLVED_BAT:
		case PAGED_MMU_DATA_RESOLVED_PTE:
			canonical |= native_aperture().intersects(walk.pa, count);
			// Active policy suppresses coarse DBAT host aliases. Nonidentity
			// BAT RAM must therefore use its real physical endpoint, rather
			// than assuming that a same-number host page was re-aliased.
			if (status == PAGED_MMU_DATA_RESOLVED_BAT && walk.pa != address &&
			    ram_extent_for_span(walk.pa, count, 0) >= 0) canonical = true;
			break;
		case PAGED_MMU_DATA_PROTECTION:
		case PAGED_MMU_DATA_TRANSLATION_MISS:
		case PAGED_MMU_DATA_DIRECT_STORE:
			canonical = true; // Only the canonical transaction may mint a fault.
			break;
		default:
			return NativeGuard::Refused;
		}
		done += count;
	}
	if (live_pair_current(context) != LivePairStatus::Same ||
	    generation != native_aperture().generation() || !native_aperture().active() ||
	    geometry_generation != g_geometry.generation || !g_geometry.configured || g_geometry.poisoned)
		return NativeGuard::Refused;
	return canonical ? NativeGuard::CanonicalRequired : NativeGuard::LegacyExcluded;
}

nkdr::DataTransactionResult execute_native_live(const nkdr::DataAccessRequest &r)
{
	// No lifecycle acquisition or default-on policy is hidden in this accessor.
	// A Mach fault handler has no executing CPU TLS; the canonical facade then
	// refuses it without callback effects, rather than skipping the instruction.
	if (!native_aperture().active() ||
	    (r.width != 1 && r.width != 2 && r.width != 4 && r.width != 8) ||
	    (r.source.bits() & (r.width - 1u))) {
		nkdr::DataTransactionResult result;
		result.status = nkdr::DataTransactionStatus::Rejected;
		result.reject = !native_aperture().active()
			? nkdr::DataRejectCause::BackingUnsupported
			: (r.width != 1 && r.width != 2 && r.width != 4 && r.width != 8)
				? nkdr::DataRejectCause::UnsupportedWidth
				: nkdr::DataRejectCause::Unaligned;
		result.dar = r.source.bits();
		result.store_fault = r.kind == nkdr::AccessKind::DataWrite;
		return result;
	}
	return nkdr::guest_data_mmu_execute_live(r);
}

} }

namespace newsheep { namespace nkdr {
namespace {
/* Additional policy bound: at most 1024 EA/page fragments, even if aliases
 * collapse to fewer than the ABI's 512 physical pages. No retained host pointer. */
const size_t kOfSegments = 1024;
struct OfSegment {
    uint32_t ea, length, pa, output;
    int extent;
    paged_mmu_data_walk_t walk;
    uint32_t metadata[17];
    unsigned metadata_count;
};
struct OfRc { uint32_t pa, before, after; };
struct OfInvocation {
    internal::GuestDataMmuCpuSnapshot cpu;
    uint64_t geometry, registry, firmware;
    uint32_t input_bytes;
    bool planned;
    std::vector<OfSegment> inputs;
    OfInvocation() : geometry(0), registry(0), firmware(0), input_bytes(0), planned(false) {}
};
struct OfPlan {
    OfInvocation *inv;
    bool consumed;
    std::vector<OfSegment> outputs;
    std::vector<OfRc> rc;
    NsOfGuestSpan spans[NS_OFCI_MAX_OUTPUTS];
    uint32_t count;
    OfPlan() : inv(nullptr), consumed(false), count(0) {}
};
static bool of_overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m)
{
    return n && m && uint64_t(a) < uint64_t(b) + m && uint64_t(b) < uint64_t(a) + n;
}
static bool of_span(uint32_t ea, uint32_t n)
{
    return !n || (ea && ea != UINT32_MAX && uint64_t(ea) + n <= UINT64_C(0x100000000));
}
static bool of_ram(uint32_t pa, uint32_t n, int extent, uint8_t **host = nullptr)
{
    return !span_hits_trapped_mmio(pa,n,kSiteWritableRamSpanOwner) &&
           !span_hits_mmio_aperture(pa,n) && ram_extent_for_span(pa,n,host) == extent;
}
static bool of_walk_same(const paged_mmu_data_walk_t &a, const paged_mmu_data_walk_t &b)
{
    /* R/C can legitimately be set by our earlier input reads. Every other
     * selection/permission bit, including earlier-match precedence, is fresh. */
    return a.status == b.status && a.ea == b.ea && a.pa == b.pa &&
        a.relevant_sr == b.relevant_sr && a.selected_key == b.selected_key &&
        a.pp == b.pp && a.bat_pair == b.bat_pair && a.pte_slot == b.pte_slot &&
        a.bat_upper == b.bat_upper && a.bat_lower == b.bat_lower &&
        a.pte0_address == b.pte0_address && a.pte1_address == b.pte1_address &&
        a.pte0 == b.pte0 && (a.pte1 & ~kPteRcMask) == (b.pte1 & ~kPteRcMask) &&
        a.pte_secondary == b.pte_secondary;
}
static bool of_read_metadata(void *opaque, uint32_t pa, uint32_t *out)
{
    auto &s=*static_cast<OfSegment *>(opaque);
    // At most sixteen rejected PTE0 words plus the selected PTE1 word.
    if (s.metadata_count==17 || !live_read_phys_be32(nullptr,pa,out)) return false;
    s.metadata[s.metadata_count++]=pa; return true;
}
static bool of_walk_segments(const OfInvocation &inv, uint32_t ea, uint32_t n,
                             bool write, uint32_t output, std::vector<OfSegment> &v)
{
    if (!of_span(ea,n)) return false;
    for (uint32_t done = 0; done < n;) {
        if (v.size() == kOfSegments) return false;
        OfSegment s = {};
        s.ea = ea + done; s.length = std::min(n-done, 0x1000u-(s.ea&0xfffu)); s.output=output;
        const auto status = paged_mmu_walk_data(&inv.cpu.state,s.ea,write,of_read_metadata,&s,&s.walk);
        if (status != PAGED_MMU_DATA_RESOLVED_REAL && status != PAGED_MMU_DATA_RESOLVED_BAT &&
            status != PAGED_MMU_DATA_RESOLVED_PTE) return false;
        s.pa=s.walk.pa; s.extent=ram_extent_for_span(s.pa,s.length,nullptr);
        if (s.extent < 0 || !of_ram(s.pa,s.length,s.extent)) return false;
        v.push_back(s); done += s.length;
    }
    return true;
}
static bool of_alias(const OfSegment &a, const OfSegment &b)
{
    return of_overlap(a.ea,a.length,b.ea,b.length) || of_overlap(a.pa,a.length,b.pa,b.length);
}
static bool of_metadata_overlap(const OfSegment &data, const OfSegment &translation)
{
    for (unsigned k=0;k<translation.metadata_count;++k)
        if (of_overlap(data.pa,data.length,translation.metadata[k],4)) return true;
    return false;
}
static bool of_cohort(const std::vector<OfSegment> &in, const std::vector<OfSegment> &out)
{
    uint32_t pages[NS_OFCI_MAX_RAM_PAGES]; size_t count=0;
    for (unsigned set=0; set<2; ++set) {
        const auto &v=set?out:in;
        for (size_t i=0;i<v.size();++i) {
            const auto &s=v[i]; const uint32_t page=s.pa&~0xfffu;
            if (std::find(pages,pages+count,page)==pages+count) {
                if (count==NS_OFCI_MAX_RAM_PAGES) return false;
                pages[count++]=page;
            }
            for (const auto &t:in) {
                if (set && of_alias(s,t)) return false;
                /* Conservative HTAB policy: guest data cannot overlap any
                 * selected translation metadata in this cohort. Otherwise an
                 * R/C update could itself change input or output authority. */
                if (of_metadata_overlap(s,t)) return false;
            }
            for (size_t j=0;j<out.size();++j) {
                if (set && j<i && of_alias(s,out[j])) return false;
                if (of_metadata_overlap(s,out[j])) return false;
            }
        }
    }
    return true;
}
static bool of_add_rc(std::vector<OfRc> &rc, const OfSegment &s, bool write)
{
    if (s.walk.status != PAGED_MMU_DATA_RESOLVED_PTE) return true;
    uint32_t current;
    if (!live_read_phys_be32(nullptr,s.walk.pte1_address,&current) ||
        (current&~kPteRcMask)!=(s.walk.pte1&~kPteRcMask)) return false;
    const uint32_t bits=kPteReferenced|(write?kPteChanged:0);
    for (auto &r:rc) if (r.pa==s.walk.pte1_address) {
        if (r.before!=current) return false;
        r.after|=bits; return true;
    }
    rc.push_back({s.walk.pte1_address,current,current|bits}); return true;
}
}

struct OfciGuestMemoryLive::Impl {
    NsOfGuestMemoryProvider api;
    OfInvocation *inv;
    OfPlan *plan;
    uint64_t firmware;
    bool retired, faulted;
    Impl() : api(), inv(nullptr), plan(nullptr), firmware(1), retired(false), faulted(false) {
        api.abi=NS_OFCI_GUEST_MEMORY_ABI; api.struct_size=sizeof(api); api.opaque=this;
        api.begin=begin; api.read_copy=read; api.plan_write=prepare; api.revalidate=validate;
        api.commit=commit; api.release_plan=release; api.end=end;
    }
    ~Impl() { delete plan; delete inv; }
    bool current() const {
        internal::GuestDataMmuCpuSnapshot now;
        return inv && !faulted && inv->firmware==firmware &&
            g_geometry.configured && !g_geometry.poisoned && inv->geometry==g_geometry.generation &&
            inv->registry==MMIOBusRegistryGeneration() &&
            internal::guest_data_mmu_live_capture_cpu_snapshot(&now) &&
            now.owner_cookie && now.scope_serial &&
            now.same_exception_delivery_state(inv->cpu) &&
            cpu_pml_register_parity(now.state,inv->cpu.state);
    }
    bool rewalk(const std::vector<OfSegment> &v, bool write) const {
        for (const auto &s:v) {
            OfSegment fresh = {};
            paged_mmu_walk_data(&inv->cpu.state,s.ea,write,of_read_metadata,&fresh,&fresh.walk);
            if (!of_walk_same(fresh.walk,s.walk) || fresh.metadata_count!=s.metadata_count ||
                !std::equal(fresh.metadata,fresh.metadata+fresh.metadata_count,s.metadata) ||
                !of_ram(s.pa,s.length,s.extent)) return false;
        }
        return true;
    }
    bool valid_plan() const {
        return plan && !plan->consumed && current() &&
            rewalk(inv->inputs,false) && rewalk(plan->outputs,true) && current();
    }
    NsOfGuestMemoryStatus fatal() { faulted=true; return NS_OF_GUEST_MEMORY_UNREPORTED_FATAL; }
    NsOfGuestMemoryStatus publish_rc(std::vector<OfRc> &rc) {
        bool changed=false;
        for (const auto &r:rc) {
            if (r.before==r.after) continue;
            uint32_t observed=0;
            const auto status=internal::guest_data_mmu_live_compare_exchange_be32_ram_word(
                r.pa,r.before,r.after,&observed);
            if (status!=internal::GuestDataMmuBe32RamCasStatus::Exchanged)
                return changed?fatal():NS_OF_GUEST_MEMORY_REFUSED;
            changed=true;
        }
        return NS_OF_GUEST_MEMORY_OK;
    }
    static Impl *owner(void *p) { return static_cast<Impl *>(p); }
    static NsOfGuestMemoryStatus begin(void *p,NsOfGuestInvocation **out) noexcept {
        if (!p || !out) return NS_OF_GUEST_MEMORY_REFUSED;
        *out=nullptr; auto &s=*owner(p);
        if (s.inv || s.plan || s.faulted || !g_geometry.configured || g_geometry.poisoned)
            return NS_OF_GUEST_MEMORY_REFUSED;
        try {
            auto *i=new OfInvocation;
            if (!internal::guest_data_mmu_live_capture_cpu_snapshot(&i->cpu) ||
                !i->cpu.owner_cookie || !i->cpu.scope_serial) { delete i; return NS_OF_GUEST_MEMORY_REFUSED; }
            try { i->inputs.reserve(kOfSegments); } catch (...) { delete i; throw; }
            i->geometry=g_geometry.generation; i->registry=MMIOBusRegistryGeneration();
            i->firmware=s.firmware; s.inv=i;
            if (!s.current()) { delete s.inv; s.inv=nullptr; return NS_OF_GUEST_MEMORY_REFUSED; }
            *out=reinterpret_cast<NsOfGuestInvocation *>(i); return NS_OF_GUEST_MEMORY_OK;
        } catch (...) { return NS_OF_GUEST_MEMORY_REFUSED; }
    }
    static NsOfGuestMemoryStatus read(void *p,NsOfGuestInvocation *i,uint32_t ea,uint32_t n,void *dst) noexcept {
        if (!p) return NS_OF_GUEST_MEMORY_REFUSED;
        auto &s=*owner(p);
        if (reinterpret_cast<OfInvocation *>(i)!=s.inv || !s.current() || s.inv->planned ||
            (n&&!dst) || n>NS_OFCI_MAX_BUFFER_BYTES-s.inv->input_bytes) return NS_OF_GUEST_MEMORY_REFUSED;
        try {
            std::vector<OfSegment> additions; additions.reserve(kOfSegments);
            if (!of_walk_segments(*s.inv,ea,n,false,0,additions) ||
                additions.size()+s.inv->inputs.size()>kOfSegments) return NS_OF_GUEST_MEMORY_REFUSED;
            const size_t old=s.inv->inputs.size();
            s.inv->inputs.insert(s.inv->inputs.end(),additions.begin(),additions.end());
            const std::vector<OfSegment> empty;
            if (!of_cohort(s.inv->inputs,empty) || !s.current() || !s.rewalk(s.inv->inputs,false)) {
                s.inv->inputs.resize(old); return NS_OF_GUEST_MEMORY_REFUSED;
            }
            std::vector<OfRc> rc; rc.reserve(kOfSegments);
            for (const auto &x:additions) if (!of_add_rc(rc,x,false)) return NS_OF_GUEST_MEMORY_REFUSED;
            const auto status=s.publish_rc(rc);
            if (status!=NS_OF_GUEST_MEMORY_OK) return status;
            /* RAM ownership is serialized; after metadata publication any
             * surprising disappearance is fatal, never an ordinary retry. */
            uint32_t done=0;
            for (const auto &x:additions) {
                uint8_t *host=nullptr;
                if (!of_ram(x.pa,x.length,x.extent,&host)) return s.fatal();
                memcpy(static_cast<uint8_t *>(dst)+done,host,x.length); done+=x.length;
            }
            s.inv->input_bytes+=n; return NS_OF_GUEST_MEMORY_OK;
        } catch (...) { return NS_OF_GUEST_MEMORY_REFUSED; }
    }
    static NsOfGuestMemoryStatus prepare(void *p,NsOfGuestInvocation *i,const NsOfGuestSpan *spans,
                                         uint32_t count,NsOfGuestWritePlan **out) noexcept {
        if (!p || !out) return NS_OF_GUEST_MEMORY_REFUSED;
        *out=nullptr; auto &s=*owner(p);
        if (reinterpret_cast<OfInvocation *>(i)!=s.inv || !s.current() || s.inv->planned ||
            count>NS_OFCI_MAX_OUTPUTS || (count&&!spans)) return NS_OF_GUEST_MEMORY_REFUSED;
        OfPlan *q=nullptr;
        try {
            q=new OfPlan; q->inv=s.inv; q->count=count;
            q->outputs.reserve(kOfSegments); q->rc.reserve(2*kOfSegments);
            uint64_t total=s.inv->input_bytes;
            for (uint32_t k=0;k<count;++k) {
                q->spans[k]=spans[k]; total+=spans[k].length;
                if (total>NS_OFCI_MAX_BUFFER_BYTES ||
                    !of_walk_segments(*s.inv,spans[k].ea,spans[k].length,true,k,q->outputs) ||
                    q->outputs.size()+s.inv->inputs.size()>kOfSegments) {
                    delete q; return NS_OF_GUEST_MEMORY_REFUSED;
                }
            }
            if (!of_cohort(s.inv->inputs,q->outputs) || !s.current() || !s.rewalk(s.inv->inputs,false) ||
                !s.rewalk(q->outputs,true)) { delete q; return NS_OF_GUEST_MEMORY_REFUSED; }
            s.plan=q; s.inv->planned=true; *out=reinterpret_cast<NsOfGuestWritePlan *>(q);
            return NS_OF_GUEST_MEMORY_OK;
        } catch (...) { delete q; return NS_OF_GUEST_MEMORY_REFUSED; }
    }
    static NsOfGuestMemoryStatus validate(void *p,NsOfGuestWritePlan *q) noexcept {
        if (!p) return NS_OF_GUEST_MEMORY_REFUSED;
        auto &s=*owner(p);
        return reinterpret_cast<OfPlan *>(q)==s.plan && s.valid_plan()?NS_OF_GUEST_MEMORY_OK:NS_OF_GUEST_MEMORY_REFUSED;
    }
    static NsOfGuestMemoryStatus commit(void *p,NsOfGuestWritePlan *q,const NsOfGuestOutput *out,uint32_t count) noexcept {
        if (!p) return NS_OF_GUEST_MEMORY_REFUSED;
        auto &s=*owner(p);
        if (reinterpret_cast<OfPlan *>(q)!=s.plan || !s.valid_plan() ||
            count!=s.plan->count || (count&&!out)) return NS_OF_GUEST_MEMORY_REFUSED;
        uint8_t *destinations[kOfSegments];
        for (uint32_t k=0;k<count;++k)
            if (out[k].length>s.plan->spans[k].length || (out[k].length&&!out[k].bytes)) return NS_OF_GUEST_MEMORY_REFUSED;
        /* No allocation after durability: reserve covered the maximum union
         * of input and output PTEs. Only actual nonempty output prefixes set C. */
        s.plan->rc.clear();
        for (const auto &x:s.inv->inputs) if (!of_add_rc(s.plan->rc,x,false)) return NS_OF_GUEST_MEMORY_REFUSED;
        for (size_t k=0;k<s.plan->outputs.size();++k) {
            const auto &x=s.plan->outputs[k];
            if (!of_ram(x.pa,x.length,x.extent,&destinations[k])) return NS_OF_GUEST_MEMORY_REFUSED;
            const uint32_t offset=x.ea-s.plan->spans[x.output].ea;
            if (offset<out[x.output].length && !of_add_rc(s.plan->rc,x,true)) return NS_OF_GUEST_MEMORY_REFUSED;
        }
        if (!s.valid_plan()) return NS_OF_GUEST_MEMORY_REFUSED;
        const auto status=s.publish_rc(s.plan->rc);
        if (status!=NS_OF_GUEST_MEMORY_OK) { s.plan->consumed=true; return status; }
        s.plan->consumed=true;
        for (size_t k=0;k<s.plan->outputs.size();++k) {
            const auto &x=s.plan->outputs[k]; const auto &o=out[x.output];
            const uint32_t offset=x.ea-s.plan->spans[x.output].ea;
            if (offset<o.length) memcpy(destinations[k],static_cast<const uint8_t *>(o.bytes)+offset,
                                        std::min(x.length,o.length-offset));
        }
        return NS_OF_GUEST_MEMORY_OK;
    }
    static void release(void *p,NsOfGuestWritePlan *q) noexcept {
        if (!p) return; auto &s=*owner(p);
        if (s.plan && reinterpret_cast<OfPlan *>(q)==s.plan) { delete s.plan; s.plan=nullptr; }
        else s.faulted=true;
    }
    static void end(void *p,NsOfGuestInvocation *i) noexcept {
        if (!p) return; auto &s=*owner(p);
        if (!s.inv || reinterpret_cast<OfInvocation *>(i)!=s.inv || s.plan) { s.faulted=true; return; }
        delete s.inv; s.inv=nullptr;
    }
};
OfciGuestMemoryLive::OfciGuestMemoryLive() : impl_(new Impl) {}
OfciGuestMemoryLive::~OfciGuestMemoryLive() { delete impl_; }
const NsOfGuestMemoryProvider &OfciGuestMemoryLive::provider() const { return impl_->api; }
bool OfciGuestMemoryLive::healthy_and_drained() const {
    return !impl_->faulted && !impl_->inv && !impl_->plan;
}
bool OfciGuestMemoryLive::can_seal() const {
    return !impl_->retired && healthy_and_drained();
}
bool OfciGuestMemoryLive::retire_firmware() {
    if (!can_seal()) return false;
    impl_->retired=true; ++impl_->firmware; return true;
}
} }

namespace newsheep { namespace core99 { namespace internal {
namespace {
NativeExecutionBinding execution_binding = {};
uintptr_t execution_cpu_owner;
bool execution_native, execution_faulted, execution_busy;
}
bool bind_native_execution_owner(const NativeExecutionBinding &binding)
{
    nkdr::internal::GuestDataMmuCpuSnapshot cpu;
    if (execution_binding.opaque || !binding.opaque || !binding.can_seal || !binding.seal || !binding.pump ||
        nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu)) return false;
    execution_binding=binding; execution_cpu_owner=0;
    execution_native=execution_faulted=execution_busy=false; return true;
}
bool unbind_native_execution_owner()
{
    nkdr::internal::GuestDataMmuCpuSnapshot cpu;
    if (execution_busy || nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu)) return false;
    execution_binding=NativeExecutionBinding(); execution_cpu_owner=0;
    execution_native=execution_faulted=false; return true;
}
bool native_execution_bound() { return execution_binding.opaque != nullptr; }
bool native_execution_after_live()
{
    if (!execution_binding.opaque) return true;
    nkdr::internal::GuestDataMmuCpuSnapshot cpu;
    if (execution_faulted || execution_busy ||
        !nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu) ||
        !cpu.owner_cookie || !cpu.scope_serial ||
        (execution_cpu_owner && execution_cpu_owner!=cpu.owner_cookie)) {
        execution_faulted=true; return false;
    }
    execution_cpu_owner=cpu.owner_cookie;
    execution_busy=true;
    bool ok=false;
    try { ok=execution_binding.pump(execution_binding.opaque); } catch (...) {}
    execution_busy=false;
    nkdr::internal::GuestDataMmuCpuSnapshot after;
    ok=ok && nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&after) &&
        after.same_exception_delivery_state(cpu) && nkdr::cpu_pml_register_parity(after.state,cpu.state);
    if (!ok) execution_faulted=true;
    return ok;
}
bool native_execution_ofci_exit_pending_live()
{
    if (!execution_binding.opaque || !execution_binding.exit_pending) return false;
    if (execution_faulted || execution_busy) abort();
    nkdr::internal::GuestDataMmuCpuSnapshot before,after;
    if (!nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&before) ||
        !before.owner_cookie || !before.scope_serial ||
        (execution_cpu_owner && execution_cpu_owner!=before.owner_cookie)) abort();
    execution_cpu_owner=before.owner_cookie;
    execution_busy=true;
    bool pending=false;
    try { pending=execution_binding.exit_pending(execution_binding.opaque); }
    catch (...) { abort(); }
    execution_busy=false;
    if (!nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&after) ||
        !after.same_exception_delivery_state(before) ||
        !nkdr::cpu_pml_register_parity(after.state,before.state)) abort();
    return pending;
}
bool native_execution_before_live(const nkdr::DataAccessRequest &request)
{
    using namespace nkdr;
    if (!execution_binding.opaque) return true;
    if (!native_execution_after_live()) return false;
    if (!native_aperture().active()) { execution_faulted=true; return false; }
    // This proof is intentionally separate from the diagnostic classifier.
    // It consumes the original request under the current authenticated CPU.
    LiveContext context;
    if (capture_live_pair(&context.cpu_snapshot,&context.pml_snapshot)!=LivePairStatus::Same ||
        !context.cpu_snapshot.owner_cookie || !context.cpu_snapshot.scope_serial ||
        context.cpu_snapshot.pc!=request.fault_pc ||
        (request.kind!=AccessKind::DataRead && request.kind!=AccessKind::DataWrite)) {
        execution_faulted=true; return false;
    }
    const uint32_t ea=request.source.bits(), n=request.width;
    if (!request.source.well_formed_claim() || request.source.realm()!=GuestRealm::Effective ||
        request.source.encoding()!=GuestEncoding::RealmNative ||
        !access_kind_matches(request.source.intent(),request.kind) ||
        (request.byte_order!=GuestByteOrder::BigEndian && request.byte_order!=GuestByteOrder::LittleEndian) ||
        (n!=1 && n!=2 && n!=4 && n!=8) || (ea&(n-1u)) ||
        uint64_t(ea)+n>UINT64_C(0x100000000)) return true;
    uint32_t first=0;
    for (uint32_t done=0;done<n;) {
        paged_mmu_data_walk_t walk;
        const auto status=paged_mmu_walk_data(&context.cpu_snapshot.state,ea+done,
            request.kind==AccessKind::DataWrite,live_read_phys_be32,nullptr,&walk);
        if (status!=PAGED_MMU_DATA_RESOLVED_REAL && status!=PAGED_MMU_DATA_RESOLVED_BAT &&
            status!=PAGED_MMU_DATA_RESOLVED_PTE) return true; // Canonical DSI/refusal, no seal.
        if (!done) first=walk.pa;
        if (uint64_t(first)+done!=walk.pa) return true;
        done+=std::min(n-done,0x1000u-((ea+done)&0xfffu));
    }
    NativeSpan span;
    if (!native_aperture().capture(first,n,request.kind==AccessKind::DataWrite,&span)) return true;
    if (live_pair_current(context)!=LivePairStatus::Same || !native_aperture().current(span)) {
        execution_faulted=true; return false;
    }
    if (execution_native) return true;
    execution_busy=true;
    bool sealed=false;
    try {
        sealed=execution_binding.can_seal(execution_binding.opaque) &&
               execution_binding.seal(execution_binding.opaque);
    } catch (...) {}
    execution_busy=false;
    // The ownership decision cannot roll back into firmware after uncertainty.
    if (!sealed || live_pair_current(context)!=LivePairStatus::Same || !native_aperture().current(span)) {
        execution_faulted=true; return false;
    }
    execution_native=true;
    return true;
}
} } }

/* ===========================================================================
 * #1621 S3 PR1 -- the live XLATE adapter (NS_M18_XLATE=1, default OFF).
 * Contract and deliberate limits: include/guest_xlate.h.
 *
 * WHY HERE (technical).  This file already owns the three primitives a live software TLB
 * needs and that nothing else may duplicate: the physical PTE-word reader
 * (live_read_phys_be32, which refuses MMIO and unbacked words), the atomic big-endian
 * compare-and-swap of a PTE word in registered RAM (the R/C authority the canonical
 * transaction also uses), and the registered RAM/ROM geometry that says which physical
 * frames we actually host.  Binding the S2 library here keeps one owner for "is this PA
 * ours to serve" across the canonical transaction and the TLB.
 * WHY (plain).  The TLB must set the same R/C bits, read the same page table and refuse
 * the same unbacked frames as the slow path, or the two would disagree about one page.
 *
 * Not compiled into the standalone machine/tool harnesses (MACHINE_PROFILE_STANDALONE_TEST):
 * they link this file for the transaction adapter and do not link guest_tlb.cpp.  The one
 * exception is machine/test_guest_xlate_adapter, which defines NS_XLATE_ADAPTER_TEST; the
 * library itself is covered by machine/test_guest_tlb.
 * ======================================================================== */
#if !defined(MACHINE_PROFILE_STANDALONE_TEST) || defined(NS_XLATE_ADAPTER_TEST)
#include "guest_xlate.h"
#include "guest_vec_route.h"
#include "ns_contract_tripwire.h"   /* #2927 WP2: aperture rows */
#include "s1_lowmem_view.h"         /* Track 3.4 non-mutating probe S1a consistency */

extern "C" {
volatile uint32_t ns_xlate_requested = 0;
volatile uint32_t ns_xlate_armed = 0;
}

namespace newsheep {
namespace nkdr {
namespace {

/* One instance, CPU thread only (guest_tlb.h: not thread-safe).  Static storage so arming
 * cannot fail on allocation; ~150 KB of BSS that is never touched unless armed. */
static guest_tlb_t s_xlate_tlb;
static guest_tlb_pa_index_t s_xlate_pa_index;
static guest_xlate_counts_t s_xlate_counts;
static bool s_xlate_ready = false;

static inline bool xlate_is_static_icbi_alias(uint32_t pc, uint32_t pa)
{
	const uint32_t pc_page = pc & 0xfffff000u;
	const uint32_t pa_page = pa & 0xfffff000u;
	if (pc_page >= 0x68000000u && pc_page < 0x68100000u &&
	    pa_page == pc_page - 0x68000000u + 0x00f00000u)
		return true;
	if (pc_page == pa_page &&
	    (pa_page < 0x3000u || (pa_page >= 0x00eff000u && pa_page < 0x01000000u)))
		return true;
	return false;
}

static bool xlate_read_be32(void *, uint32_t pa, uint32_t *out_value)
{
	return live_read_phys_be32(0, pa, out_value);
}

/* The library's CAS contract: true = replaced; false with *out_current changed = the word
 * moved (re-walk); false with *out_current untouched = backend failure.  The live CAS
 * reports Failure for MMIO, unbacked or misaligned words, which must never be retried. */
static bool xlate_cas_be32(void *, uint32_t pa, uint32_t expected, uint32_t desired,
                           uint32_t *out_current)
{
	uint32_t observed = expected;
	switch (internal::guest_data_mmu_live_compare_exchange_be32_ram_word(
	            pa, expected, desired, &observed)) {
	case internal::GuestDataMmuBe32RamCasStatus::Exchanged:
		return true;
	case internal::GuestDataMmuBe32RamCasStatus::Mismatch:
		if (out_current)
			*out_current = observed;
		return false;
	default:
		return false;
	}
}

/* The architectural state the walk consumes: the CPU's own registers, captured through the
 * execution-scope provider (never the PML shadow, which is diagnostic).  MSR is taken from
 * the access, which the caller read from the same registers. */
static bool xlate_state(uint32_t msr, paged_mmu_arch_state_t *out)
{
	internal::GuestDataMmuCpuSnapshot cpu;
	if (!internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu))
		return false;
	*out = cpu.state;
	out->msr = msr;
	return true;
}

/* A page we may serve from host memory: wholly inside registered RAM and touching no
 * trapped MMIO region or MMIO aperture.  Checked once per fill, on the whole page, so a
 * later hit only needs the extent's host base. */
static bool xlate_page_servable(uint32_t pa_page)
{
	if (mmio_bus_active && MMIOBusSpanIntersects(pa_page, 0x1000u))
		return false;
	if (span_hits_mmio_aperture(pa_page, 0x1000u))
		return false;
	return ram_extent_for_span(pa_page, 0x1000u, 0) >= 0;
}

static inline bool xlate_problem(uint32_t msr) { return (msr & 0x4000u) != 0; }

/* Drop one installed entry without counting a guest invalidation: used when a fill named
 * a frame we do not host, so the next access re-walks instead of hitting a frame the
 * adapter refused to serve. */
static void xlate_forget(guest_tlb_kind_t kind, uint32_t ea)
{
	guest_tlb_forget(&s_xlate_tlb, kind, ea);
	if (kind == GUEST_TLB_WRITE)
		guest_tlb_forget(&s_xlate_tlb, GUEST_TLB_READ, ea);
}

static guest_xlate_status_t xlate_count_data(bool write, guest_xlate_status_t s)
{
	++s_xlate_counts.data[write ? 1 : 0][s];
	return s;
}

} // namespace
} // namespace nkdr
} // namespace newsheep

using namespace newsheep::nkdr;

extern "C" {
guest_tlb_t *const ns_xlate_leaf_tlb_ptr = &s_xlate_tlb;
guest_xlate_counts_t *const ns_xlate_leaf_counts_ptr = &s_xlate_counts;
const bool *const ns_xlate_leaf_ready_ptr = &s_xlate_ready;
}

/* #36 Wave 3 W3-B2: 4-way set-associative C-TLB data tables rollback knob
 * (NS_XLATE_CTLB_4WAY, default ON = 4-way 16,384 entries, =0 forces 1-way 4,096 entries).
 * Inspired by Dolphin/Ptolemy set-associative software TLB designs. */
#ifndef NS_XLATE_CTLB_4WAY_DEFAULT
#define NS_XLATE_CTLB_4WAY_DEFAULT 1
#endif
static int s_xlate_ctlb_4way = -1;

extern "C" bool guest_xlate_ctlb_4way_enabled(void)
{
	if (__builtin_expect(s_xlate_ctlb_4way < 0, 0)) {
		const char *e = getenv("NS_XLATE_CTLB_4WAY");
		s_xlate_ctlb_4way = (e && *e) ? (strcmp(e, "0") != 0) : NS_XLATE_CTLB_4WAY_DEFAULT;
		fprintf(stderr, "[XL-CTLB-4WAY] armed=%d (NS_XLATE_CTLB_4WAY, #36; %s)\n",
		        s_xlate_ctlb_4way, (e && *e) ? "env" : "default");
	}
	return s_xlate_ctlb_4way == 1;
}

extern "C" bool guest_xlate_arm(void)
{
	if (!g_geometry.configured || g_geometry.poisoned)
		return false;
	/* Keep apertures registered before arming; only the translation tables restart. */
	guest_tlb_flush_all(&s_xlate_tlb);
	guest_tlb_set_data_1way(&s_xlate_tlb, !guest_xlate_ctlb_4way_enabled());
	guest_tlb_pa_index_init(&s_xlate_pa_index);
	s_xlate_ready = true;
	return true;
}

extern "C" void guest_xlate_reset_boot(void)
{
	s_xlate_ready = false;
	/* Also advances the fetch epoch, so the JIT's C fetch memo cannot answer
	 * for a page whose tags belonged to the previous NanoKernel. */
	guest_tlb_flush_all(&s_xlate_tlb);
	guest_tlb_pa_index_init(&s_xlate_pa_index);
}

extern "C" bool guest_xlate_adapter_ready(void)
{
	return s_xlate_ready;
}

extern "C" int guest_xlate_add_aperture(const char *name, uint32_t base, uint32_t size)
{
	if (size == 0)
		return -1;
	const uint64_t lo = (uint64_t)base & ~UINT64_C(0xfff);
	uint64_t hi = ((uint64_t)base + size + 0xfffu) & ~UINT64_C(0xfff);
	if (hi > UINT64_C(0x100000000))
		hi = UINT64_C(0x100000000);
	const int idx = guest_tlb_add_aperture(&s_xlate_tlb, name, (uint32_t)lo, (uint32_t)(hi - lo));
	/* P1: the fetch paths below look the TLB up BEFORE the aperture registry, which is exact
	 * only while no entry lies in an aperture.  Fills refuse apertures, so the one way to
	 * break that is an aperture added over an existing entry: drop every entry here
	 * (apertures are registered at setup, so this costs nothing measurable). */
	if (idx >= 0)
		guest_tlb_flush_all(&s_xlate_tlb);
	return idx;
}

extern "C" int guest_xlate_add_fallback_aperture(const char *name, uint32_t base, uint32_t size,
                                                 guest_tlb_aperture_fallback_fn admit, void *opaque)
{
	if (size == 0)
		return -1;
	const uint64_t lo = (uint64_t)base & ~UINT64_C(0xfff);
	uint64_t hi = ((uint64_t)base + size + 0xfffu) & ~UINT64_C(0xfff);
	if (hi > UINT64_C(0x100000000))
		hi = UINT64_C(0x100000000);
	const int idx = guest_tlb_add_fallback_aperture(&s_xlate_tlb, name, (uint32_t)lo,
	                                                (uint32_t)(hi - lo), admit, opaque);
	if (idx >= 0)
		guest_tlb_flush_all(&s_xlate_tlb);
	return idx;
}

/* #2927 WP2 (NS_CONTRACT_TRIPWIRE=1 only; callers test the flag).  An aperture is served
 * by EA on host backing, ahead of the guest's BATs and page table (census C2).  Would the
 * guest's own map have named the same address?  pml_live_translate_arch_* is the
 * evidence-only resolver: no PP check, no R/C update, so asking changes nothing.  Bounded
 * at NS_CT_CLASSIFY_CAP walks per aperture so a hot ROM-area aperture cannot slow the boot
 * without limit; hits keep counting past the cap.  WHY (plain): would deleting this
 * shortcut change what the guest reads?  "unmapped" = the guest map has no entry at all.
 * Controls, per side (data = DBAT/PTE, fetch = IBAT/PTE): ordinary fills must agree with
 * the fill's PA and no-translation faults must come back unmapped, or the report labels
 * that side UNCLASSIFIED -- the classifier reads the paged-MMU shadow while fills walk a
 * CPU snapshot, so agreement is not given. */
static void ct_classify(NsCtClass *a, uint32_t ea, bool fetch, uint32_t want_pa)
{
	if (a->hits++ == 0)
		a->first_ea = ea;
	a->last_ea = ea;
	if (a->classified >= NS_CT_CLASSIFY_CAP)
		return;
	a->classified++;
	uint32_t pa = 0;
	const int ok = fetch ? pml_live_translate_arch_instruction(ea, &pa)
	                     : pml_live_translate_arch_data(ea, &pa);
	if (!ok)
		a->unmapped++;
	else if (pa == want_pa)
		a->same_pa++;
	else
		a->diff_pa++;
}
/* Aperture serve: "same" = the guest map would name the EA itself (the flat serve). */
static void ct_aperture_hit(int ap, uint32_t ea, bool fetch)
{
	NsCtAperture *a = ns_ct_aperture(ap, s_xlate_tlb.apertures[ap].name);
	if (a)
		ct_classify(&a->side[fetch ? 1 : 0], ea, fetch, ea);
}
/* Fill outcome as a control sample: OK must classify mapped at r.pa; a no-translation
 * fault must classify unmapped (protection faults are mapped, so they are not sampled). */
static void ct_control(const guest_tlb_fill_result_t &r, guest_tlb_fill_status_t st,
                       uint32_t ea, bool fetch)
{
	NsCtState &s = ns_ct_state();
	if (st == GUEST_TLB_FILL_OK)
		ct_classify(&s.ctl_fill[fetch ? 1 : 0], ea, fetch, r.pa);
	else if (st == GUEST_TLB_FILL_FAULT && (r.fault_bits & 0x40000000u))
		ct_classify(&s.ctl_nofill[fetch ? 1 : 0], ea, fetch, 0);
}

extern "C" bool guest_xlate_is_aperture(uint32_t ea)
{
	if (!guest_tlb_maybe_eager_aperture(&s_xlate_tlb, ea))
		return false;
	const int ap = guest_tlb_find_aperture(&s_xlate_tlb, ea);
	if (ap < 0)
		return false;
	++s_xlate_tlb.apertures[ap].hits;
	return true;
}

extern "C" bool guest_xlate_is_eager_aperture(uint32_t ea)
{
	return guest_tlb_maybe_eager_aperture(&s_xlate_tlb, ea) &&
	       guest_tlb_find_aperture(&s_xlate_tlb, ea) >= 0;
}

extern "C" bool guest_xlate_is_fallback_admitted(uint32_t ea)
{
	return guest_tlb_fallback_admitted(&s_xlate_tlb, ea);
}

extern "C" guest_xlate_status_t guest_xlate_data(uint32_t ea, uint32_t width, bool write,
                                                 uint32_t msr, uint8_t **out_host,
                                                 uint32_t *out_pa, uint32_t *out_fault_bits)
{
	if (!s_xlate_ready || width == 0 || (msr & 0x10u) == 0)
		return xlate_count_data(write, GUEST_XLATE_UNSERVED);
	/* An aperture is decided on the first byte, before the straddle test, so an operand
	 * that starts in an emulator-invented region keeps exactly today's route even when it
	 * runs off the region's end (the existing routes already refuse such straddles). */
	if (__builtin_expect(guest_tlb_maybe_eager_aperture(&s_xlate_tlb, ea), 0)) {
		const int ap = guest_tlb_find_aperture(&s_xlate_tlb, ea);
		if (ap >= 0) {
			++s_xlate_tlb.apertures[ap].hits;
			if (ns_ct_on())
				ct_aperture_hit(ap, ea, false);
			return xlate_count_data(write, GUEST_XLATE_APERTURE);
		}
	}
	/* A span that crosses a 4 KiB page needs two translations and possibly two faults in
	 * architectural order; the composite canonical path already does exactly that. */
	if ((ea & 0xfffu) + (uint64_t)width > 0x1000u)
		return xlate_count_data(write, GUEST_XLATE_STRADDLE);
	const guest_tlb_kind_t kind = write ? GUEST_TLB_WRITE : GUEST_TLB_READ;
	uint32_t pa = 0;
	if (!guest_tlb_lookup(&s_xlate_tlb, kind, ea, xlate_problem(msr), &pa)) {
		paged_mmu_arch_state_t st;
		if (!xlate_state(msr, &st))
			return xlate_count_data(write, GUEST_XLATE_UNSERVED);
		guest_tlb_fill_result_t r;
		const guest_tlb_fill_status_t fill = guest_tlb_fill(&s_xlate_tlb, kind, &st, ea,
		                                                    xlate_read_be32, xlate_cas_be32, 0, &r);
		if (ns_ct_on())   /* #2927: data-side controls for the aperture classifier */
			ct_control(r, fill, ea, false);
		switch (fill) {
		case GUEST_TLB_FILL_OK:
			if (!xlate_page_servable(r.pa & 0xfffff000u)) {
				xlate_forget(kind, ea);
				return xlate_count_data(write, GUEST_XLATE_UNSERVED);
			}
			pa = r.pa;
			break;
		case GUEST_TLB_FILL_FAULT:
			if (out_fault_bits)
				*out_fault_bits = r.fault_bits;
			return xlate_count_data(write, GUEST_XLATE_FAULT);
		case GUEST_TLB_FILL_APERTURE:
			if (ns_ct_on() && r.aperture >= 0)
				ct_aperture_hit(r.aperture, ea, false);
			return xlate_count_data(write, GUEST_XLATE_APERTURE);
		default:
			return xlate_count_data(write, GUEST_XLATE_UNSERVED);
		}
	}
	uint8_t *host = 0;
	if (ram_extent_for_span(pa, width, &host) < 0) {
		/* An installed entry whose frame stopped being hosted (geometry reset): never
		 * serve it, and make the next access walk again. */
		xlate_forget(kind, ea);
		return xlate_count_data(write, GUEST_XLATE_UNSERVED);
	}
	if (out_host)
		*out_host = host;
	if (out_pa)
		*out_pa = pa;
	return xlate_count_data(write, GUEST_XLATE_OK);
}

extern "C" guest_xlate_status_t guest_xlate_probe_ram_nopte_mutate(
	uint32_t ea, uint32_t width, bool write, uint32_t msr,
	bool s1_low_armed, uint32_t static_low_end,
	uint32_t *out_pa0, uint32_t *out_pa1)
{
	if (out_pa0)
		*out_pa0 = 0;
	if (out_pa1)
		*out_pa1 = 0;
	if (!s_xlate_ready || width == 0 || (msr & 0x10u) == 0)
		return GUEST_XLATE_UNSERVED;
	const uint64_t ea_end = (uint64_t)ea + (uint64_t)width;
	if (ea_end > UINT64_C(0x100000000))
		return GUEST_XLATE_UNSERVED;
	if (MMIOApertureSpanInRange(ea, width) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(ea, width)))
		return GUEST_XLATE_APERTURE;
	const uint32_t off0 = ea & 0xfffu;
	const bool straddle = (uint64_t)off0 + (uint64_t)width > 0x1000u;
	const uint32_t len0 = straddle ? (0x1000u - off0) : width;
	const uint32_t page1 = straddle ? ((ea & 0xfffff000u) + 0x1000u) : 0u;
	const uint32_t len1 = straddle ? (width - len0) : 0u;
	if (len1 > 0x1000u)
		return GUEST_XLATE_UNSERVED;
	if (guest_xlate_is_eager_aperture(ea) ||
	    (straddle && guest_xlate_is_eager_aperture(page1)))
		return GUEST_XLATE_APERTURE;

	const guest_tlb_kind_t kind = write ? GUEST_TLB_WRITE : GUEST_TLB_READ;
	const uint32_t tlb_tag_flags = (xlate_problem(msr) ? 0x2u : 0x0u) | 0x1u;
	const unsigned nways = s_xlate_tlb.data_1way_mode ? 1u : GUEST_TLB_DATA_WAYS;

	paged_mmu_arch_state_t st;
	bool st_valid = false;

	auto probe_page = [&](uint32_t p_ea, uint32_t p_len, uint32_t *out_pa) -> guest_xlate_status_t {
		auto check_pa_servable = [&](uint32_t pa, uint32_t pa_page) -> bool {
			if (!xlate_page_servable(pa_page) || ram_extent_for_span(pa, p_len, 0) < 0)
				return false;
			if (!(s1_low_armed && p_ea >= static_low_end) &&
			    !s1::xlate_low_consistent(p_ea, pa, s1_low_armed))
				return false;
			return true;
		};

		/* Stat-neutral C-TLB hit fast-path: never bumps stats.hits/misses or
		 * inserts entries. A hit in GUEST_TLB_WRITE already proved PP write
		 * permission and PTE.C==1 at fill time; GUEST_TLB_READ proved PTE.R==1. */
		const uint32_t slot = (p_ea >> 12) & (GUEST_TLB_ENTRIES - 1u);
		const uint32_t want_tag = (p_ea & 0xfffff000u) | tlb_tag_flags;
		const guest_tlb_entry_t *const ways = s_xlate_tlb.table[kind][slot];
		for (unsigned w = 0; w < nways; ++w) {
			if (ways[w].tag == want_tag) {
				const uint32_t pa_page = ways[w].pa_page;
				const uint32_t pa = pa_page | (p_ea & 0xfffu);
				if (!check_pa_servable(pa, pa_page))
					return GUEST_XLATE_UNSERVED;
				if (out_pa)
					*out_pa = pa;
				return GUEST_XLATE_OK;
			}
		}

		if (!st_valid) {
			if (!xlate_state(msr, &st))
				return GUEST_XLATE_UNSERVED;
			st_valid = true;
		}
		paged_mmu_data_walk_t walk = {};
		const paged_mmu_data_walk_status_t ws =
			paged_mmu_walk_data(&st, p_ea, write, xlate_read_be32, nullptr, &walk);
		switch (ws) {
		case PAGED_MMU_DATA_RESOLVED_BAT:
		case PAGED_MMU_DATA_RESOLVED_PTE: {
			const uint32_t pa = walk.pa;
			if (!check_pa_servable(pa, pa & 0xfffff000u))
				return GUEST_XLATE_UNSERVED;
			if (out_pa)
				*out_pa = pa;
			return GUEST_XLATE_OK;
		}
		case PAGED_MMU_DATA_TRANSLATION_MISS:
			if (guest_tlb_fallback_admitted(&s_xlate_tlb, p_ea))
				return GUEST_XLATE_APERTURE;
			return GUEST_XLATE_FAULT;
		case PAGED_MMU_DATA_PROTECTION:
			return GUEST_XLATE_FAULT;
		default:
			return GUEST_XLATE_UNSERVED;
		}
	};

	uint32_t pa0 = 0, pa1 = 0;
	const guest_xlate_status_t s0 = probe_page(ea, len0, &pa0);
	if (s0 != GUEST_XLATE_OK)
		return s0;
	if (straddle) {
		const guest_xlate_status_t s1_res = probe_page(page1, len1, &pa1);
		if (s1_res != GUEST_XLATE_OK)
			return s1_res;
	}
	if (out_pa0)
		*out_pa0 = pa0;
	if (out_pa1)
		*out_pa1 = pa1;
	return GUEST_XLATE_OK;
}

/* VPC installs its own page zero. The static alias belongs to Mac OS and
 * must stay put for host users. Accept a different CPU frame only under an
 * independently established foreign translation AND exception context.
 * le_access already applied the address XOR and masked LE in the access
 * MSR. Require the real executing CPU to corroborate that exact transition.
 * A fresh, permission-checked PTE walk and the pointer the accessor will
 * actually consume must agree with the grant. No BAT, aperture or stale hit. */
extern "C" bool guest_xlate_foreign_low_matches(uint32_t pc, uint32_t ea, uint32_t width,
                                                bool write, uint32_t msr, uint32_t pa, uint8_t *host)
{
	internal::GuestDataMmuCpuSnapshot cpu;
	const NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	if (!s_xlate_ready || !host || !width || (ea & 0xfffu) + (uint64_t)width > 4096 ||
	    (msr & 0x11u) != 0x10u || !id.foreign_active || !id.corroborated || !id.kernel_sdr1 ||
	    !internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu) || !cpu.owner_cookie ||
	    !cpu.scope_serial || cpu.pc != pc || cpu.state.msr != (msr | 1u) ||
	    !cpu.state.sdr1 || !cpu.sprg0 || ns_nk_identity_kernel_context(cpu.state.sdr1) ||
	    ns_guest_vec::classify(cpu.state.sdr1, cpu.sprg0) != ns_guest_vec::Realm::Foreign)
		return false;
	paged_mmu_data_walk_t walk = {};
	if (paged_mmu_walk_data(&cpu.state, ea, write, xlate_read_be32, nullptr, &walk) !=
	        PAGED_MMU_DATA_RESOLVED_PTE || walk.pa != pa ||
	    guest_xlate_served_host(ea, width, msr) != host)
		return false;
	static unsigned receipts;
	if (receipts < 4)
		fprintf(stderr, "[XLATE] FOREIGN-LE-LOW #%u pc=%08x ea=%08x pa=%08x width=%u "
		        "write=%u sdr1=%08x sprg0=%08x pte_at=%08x\n", ++receipts, pc, ea, pa,
		        width, unsigned(write), cpu.state.sdr1, cpu.sprg0, walk.pte1_address);
	return true;
}

extern "C" uint8_t *guest_xlate_served_host(uint32_t ea, uint32_t width, uint32_t msr)
{
	/* A raw peek: guest_tlb_lookup() would count a second hit for one access.  Both data
	 * tables are consulted: a store was granted from the WRITE table, and the READ slot it
	 * shares may since hold another page's read entry (the tables are direct-mapped
	 * independently), so READ-only would wrongly report a granted store as ungranted. */
	const uint32_t slot = (ea >> 12) & (GUEST_TLB_ENTRIES - 1u);
	const uint32_t tag = (ea & 0xfffff000u) | (xlate_problem(msr) ? 0x2u : 0u) | 0x1u;
	const guest_tlb_kind_t kinds[2] = { GUEST_TLB_READ, GUEST_TLB_WRITE };
	const unsigned nways = s_xlate_tlb.data_1way_mode ? 1u : GUEST_TLB_DATA_WAYS;
	for (unsigned k = 0; k < 2; ++k) {
		const guest_tlb_entry_t *ways = s_xlate_tlb.table[kinds[k]][slot];
		for (unsigned w = 0; w < nways; ++w) {
			uint8_t *host = 0;
			if (ways[w].tag == tag &&
			    ram_extent_for_span(ways[w].pa_page | (ea & 0xfffu), width, &host) >= 0)
				return host;
		}
	}
	++s_xlate_counts.served_peek_miss;
	return 0;
}

extern "C" guest_xlate_status_t guest_xlate_fetch(uint32_t pc, uint32_t msr, uint32_t *out_word,
                                                  uint32_t *out_pa)
{
	guest_xlate_status_t s = GUEST_XLATE_UNSERVED;
	uint32_t pa = 0;
	if (!s_xlate_ready || (msr & 0x20u) == 0 || (pc & 3u) != 0) {
		++s_xlate_counts.fetch[s];
		return s;
	}
	/* P1: lookup first, then the aperture registry only on a miss (see guest_xlate_fetch_pa). */
	if (!guest_tlb_lookup(&s_xlate_tlb, GUEST_TLB_FETCH, pc, xlate_problem(msr), &pa)) {
		if (__builtin_expect(guest_tlb_maybe_eager_aperture(&s_xlate_tlb, pc), 0)) {
			const int ap = guest_tlb_find_aperture(&s_xlate_tlb, pc);
			if (ap >= 0) {
				++s_xlate_tlb.apertures[ap].hits;
				if (ns_ct_on())
					ct_aperture_hit(ap, pc, true);
				++s_xlate_counts.fetch[GUEST_XLATE_APERTURE];
				return GUEST_XLATE_APERTURE;
			}
		}
		paged_mmu_arch_state_t st;
		guest_tlb_fill_result_t r;
		if (!xlate_state(msr, &st)) {
			++s_xlate_counts.fetch[s];
			return s;
		}
		const guest_tlb_fill_status_t fill = guest_tlb_fill(&s_xlate_tlb, GUEST_TLB_FETCH, &st,
		                                                    pc, xlate_read_be32, xlate_cas_be32, 0, &r);
		if (ns_ct_on())   /* #2927: fetch-side controls (IBAT/PTE) */
			ct_control(r, fill, pc, true);
		switch (fill) {
		case GUEST_TLB_FILL_OK:
			pa = r.pa;
			break;
		case GUEST_TLB_FILL_FAULT:
			s = GUEST_XLATE_FAULT;
			++s_xlate_counts.fetch[s];
			return s;
		case GUEST_TLB_FILL_APERTURE:
			if (ns_ct_on() && r.aperture >= 0)
				ct_aperture_hit(r.aperture, pc, true);
			s = GUEST_XLATE_APERTURE;
			++s_xlate_counts.fetch[s];
			return s;
		default:
			++s_xlate_counts.fetch[s];
			return s;
		}
	}
	/* Instruction words come from RAM or the ROM image; MMIO is never fetched from host
	 * bytes.  live_read_phys_be32 refuses MMIO and anything outside RAM, so ROM is read
	 * through its own registered extent. */
	uint32_t word = 0;
	uint8_t *host = 0;
	if (!live_read_phys_be32(0, pa, &word)) {
		if (rom_span(pa, 4, &host)) {
			word = load_be32_bytes(host);
		} else {
			guest_tlb_forget(&s_xlate_tlb, GUEST_TLB_FETCH, pc);
			++s_xlate_counts.fetch[s];
			return s;
		}
	}
	if (out_word)
		*out_word = word;
	if (out_pa)
		*out_pa = pa;
	++s_xlate_counts.fetch[GUEST_XLATE_OK];
	return GUEST_XLATE_OK;
}

extern "C" guest_xlate_status_t guest_xlate_fetch_pa(uint32_t pc, uint32_t msr, uint32_t *out_pa)
{
	/* Same order as guest_xlate_fetch (lookup, then aperture, then fill), so an EA gets the
	 * same verdict from both.  Uncounted aperture test: this runs once per cached block
	 * dispatch, and the aperture hit counters mean "accesses served flat".
	 * P1 order change (was aperture first): a TLB hit is never an aperture EA, because
	 * guest_tlb_fill() refuses apertures before filling and guest_xlate_add_aperture() drops
	 * every entry, so testing the TLB first gives the same verdict.  WHY: this runs on every
	 * IR=1 JIT dispatch (~770 M per boot on the P1 baseline, ~300 M of them arena code), and
	 * the linear aperture scan was ~2.6% of the CPU thread (p1/P-X sample) -- paid before a
	 * TLB hit that answered anyway.  Plain terms: check the fast cache before the slow list.
	 * Not established: anything about an EA whose aperture registration changes while a
	 * TLB entry for it exists -- add_aperture's flush is what rules that out. */
	if (!s_xlate_ready || (msr & 0x20u) == 0 || (pc & 3u) != 0)
		return GUEST_XLATE_UNSERVED;
	uint32_t pa = 0;
	if (!guest_tlb_lookup(&s_xlate_tlb, GUEST_TLB_FETCH, pc, xlate_problem(msr), &pa)) {
		if (__builtin_expect(guest_tlb_maybe_eager_aperture(&s_xlate_tlb, pc), 0) &&
		    guest_tlb_find_aperture(&s_xlate_tlb, pc) >= 0)
			return GUEST_XLATE_APERTURE;
		paged_mmu_arch_state_t st;
		guest_tlb_fill_result_t r;
		if (!xlate_state(msr, &st))
			return GUEST_XLATE_UNSERVED;
		switch (guest_tlb_fill(&s_xlate_tlb, GUEST_TLB_FETCH, &st, pc, xlate_read_be32,
		                       xlate_cas_be32, 0, &r)) {
		case GUEST_TLB_FILL_OK:
			pa = r.pa;
			break;
		case GUEST_TLB_FILL_FAULT:
			return GUEST_XLATE_FAULT;
		case GUEST_TLB_FILL_APERTURE:
			return GUEST_XLATE_APERTURE;
		default:
			return GUEST_XLATE_UNSERVED;
		}
		/* guest_xlate_fetch drops a fetch entry whose frame it cannot read a word from
		 * (MMIO, unhosted); do the same at fill time, so every FETCH entry a later hit
		 * returns names a frame the decode fill can read.  Plain terms: never let the
		 * cache believe in code at an address we cannot actually read code from. */
		uint32_t word = 0;
		if (!live_read_phys_be32(0, pa & ~3u, &word) && !rom_span(pa & ~3u, 4, 0)) {
			guest_tlb_forget(&s_xlate_tlb, GUEST_TLB_FETCH, pc);
			return GUEST_XLATE_UNSERVED;
		}
	}
	if (!xlate_is_static_icbi_alias(pc, pa))
		guest_tlb_pa_index_record(&s_xlate_pa_index, pa, pc);
	if (out_pa)
		*out_pa = pa;
	return GUEST_XLATE_OK;
}

static guest_tlb_resolve_status_t xlate_hle_finalize(
	guest_tlb_resolve_status_t s, uint32_t ea, bool write, uint32_t pa,
	uint8_t **out_host, uint32_t *out_pa)
{
	++s_xlate_counts.hle[s];
	switch (s) {
	case GUEST_TLB_RESOLVE_TLB:
	case GUEST_TLB_RESOLVE_MAP:
	case GUEST_TLB_RESOLVE_PAGE_LIST:
	case GUEST_TLB_RESOLVE_REAL: {
		uint8_t *host = 0;
		if (!xlate_page_servable(pa & 0xfffff000u) || ram_extent_for_span(pa, 1, &host) < 0) {
			/* The map names a frame we do not host (or a trapped MMIO/aperture
			 * page): report it as refused so the caller keeps its existing route
			 * instead of dereferencing a foreign/MMIO frame, and drop the entry
			 * the fill installed so no CPU lane is served from it. */
			if (s == GUEST_TLB_RESOLVE_MAP)
				xlate_forget(write ? GUEST_TLB_WRITE : GUEST_TLB_READ, ea);
			--s_xlate_counts.hle[s];
			s = GUEST_TLB_RESOLVE_REFUSED_OTHER;
			++s_xlate_counts.hle[s];
			return s;
		}
		if (out_host)
			*out_host = host;
		if (out_pa)
			*out_pa = pa;
		return s;
	}
	default:
		return s;
	}
}

extern "C" guest_tlb_resolve_status_t guest_xlate_hle_resolve(
	uint32_t ea, bool write, guest_tlb_page_list_fn page_list, uint8_t **out_host,
	uint32_t *out_pa)
{
	guest_tlb_resolve_status_t s = GUEST_TLB_RESOLVE_INVALID_ARGUMENT;
	paged_mmu_arch_state_t st;
	internal::GuestDataMmuCpuSnapshot cpu;
	if (!s_xlate_ready || !internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu)) {
		++s_xlate_counts.hle[s];
		return s;
	}
	st = cpu.state;
	uint32_t pa = 0;
	s = guest_tlb_resolve_effective(&s_xlate_tlb, &st, ea, write, xlate_read_be32,
	                                xlate_cas_be32, page_list, 0, &pa);
	return xlate_hle_finalize(s, ea, write, pa, out_host, out_pa);
}

extern "C" guest_tlb_resolve_status_t guest_xlate_hle_resolve_flat(
	uint32_t ea, bool write, guest_tlb_flat_page_list_info_fn flat_info, void *opaque,
	uint8_t **out_host, uint32_t *out_pa)
{
	guest_tlb_resolve_status_t s = GUEST_TLB_RESOLVE_INVALID_ARGUMENT;
	paged_mmu_arch_state_t st;
	internal::GuestDataMmuCpuSnapshot cpu;
	if (!s_xlate_ready || !internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu)) {
		++s_xlate_counts.hle[s];
		return s;
	}
	st = cpu.state;
	uint32_t pa = 0;
	s = guest_tlb_resolve_effective_flat(&s_xlate_tlb, &st, ea, write, xlate_read_be32,
	                                     xlate_cas_be32, flat_info, opaque, &pa);
	return xlate_hle_finalize(s, ea, write, pa, out_host, out_pa);
}

extern "C" void guest_xlate_pa_index_record(uint32_t pa_page, uint32_t ea_page)
{
	if (!s_xlate_ready || xlate_is_static_icbi_alias(ea_page, pa_page))
		return;
	guest_tlb_pa_index_record(&s_xlate_pa_index, pa_page, ea_page);
}

extern "C" unsigned guest_xlate_pa_index_take_aliases(uint32_t pa_page, uint32_t exclude_ea_page,
                                                      uint32_t *out, unsigned cap,
                                                      bool *out_overflow)
{
	if (!s_xlate_ready) {
		if (out_overflow)
			*out_overflow = false;
		return 0;
	}
	return guest_tlb_pa_index_take_aliases(&s_xlate_pa_index, pa_page, exclude_ea_page,
	                                       out, cap, out_overflow);
}

extern "C" void guest_xlate_pa_index_reset(void)
{
	guest_tlb_pa_index_reset(&s_xlate_pa_index);
}

extern "C" void guest_xlate_get_pa_index_stats(guest_tlb_pa_index_stats_t *out)
{
	if (out)
		*out = s_xlate_pa_index.stats;
}

extern "C" void guest_xlate_invalidate_page(uint32_t ea)
{
	++s_xlate_counts.tlbie;
	guest_tlb_invalidate_page(&s_xlate_tlb, ea);
}

extern "C" void guest_xlate_flush_all(const char *why)
{
	if (!why) why = "other";
	if (!strcmp(why, "mtsr")) ++s_xlate_counts.flush_mtsr;
	else if (!strcmp(why, "mtsdr1")) ++s_xlate_counts.flush_sdr1;
	else if (!strcmp(why, "bat")) ++s_xlate_counts.flush_bat;
	else if (!strcmp(why, "tlbia")) ++s_xlate_counts.flush_tlbia;
	else if (!strcmp(why, "host-bat")) ++s_xlate_counts.flush_host_bat;
	else ++s_xlate_counts.flush_other;
	guest_tlb_flush_all(&s_xlate_tlb);
}

extern "C" void guest_xlate_flush_segment(uint32_t sr_idx)
{
	if (sr_idx >= 16u)
		return;
	++s_xlate_counts.flush_mtsr;
	guest_tlb_flush_segment(&s_xlate_tlb, sr_idx);
}

extern "C" void guest_xlate_flush_bat(bool is_dbat, uint32_t old_batu, uint32_t new_batu)
{
	if (((old_batu | new_batu) & 3u) == 0)
		return;
	++s_xlate_counts.flush_bat;
	guest_tlb_flush_bat(&s_xlate_tlb, is_dbat, old_batu, new_batu);
}

extern "C" void guest_xlate_get_counts(guest_xlate_counts_t *out)
{
	if (out)
		*out = s_xlate_counts;
}

extern "C" void guest_xlate_get_tlb_stats(guest_tlb_stats_t *out)
{
	if (out)
		*out = s_xlate_tlb.stats;
}

extern "C" void guest_xlate_report_apertures(FILE *out, const char *prefix)
{
	for (uint32_t i = 0; i < s_xlate_tlb.aperture_count; ++i) {
		const guest_tlb_aperture_t &a = s_xlate_tlb.apertures[i];
		fprintf(out, "%s aperture=%s range=[%08x,%08llx) hits=%llu\n", prefix, a.name, a.base,
		        (unsigned long long)a.base + a.size, (unsigned long long)a.hits);
	}
}
#endif /* !MACHINE_PROFILE_STANDALONE_TEST || NS_XLATE_ADAPTER_TEST */
