/*
 *  guest_xlate.h - #1621 S3 PR1: the live XLATE adapter (NS_M18_XLATE=1, default OFF)
 *
 *  WHY (technical).  The S2 library (guest_tlb.h) answers "which frame does the guest's live
 *  map name for this EA, and must the guest take a DSI/ISI?" with no emulator wiring.  This
 *  adapter owns the one live guest_tlb_t (CPU thread only) and binds it to the emulator's
 *  physical reader, the atomic big-endian PTE compare-and-swap and the CPU register snapshot
 *  that guest_data_mmu_live.cpp already owns, so the interpreter's data seam
 *  (ppc_data_needs_canonical_dr1 / ppc_data_shadow_address), its raw fetch (do_interpret) and
 *  the host HLE accessor (vm_do_get_real_address_width, handler scope only) can serve an
 *  MSR[DR]=1 / MSR[IR]=1 access at NATMEM + PA, and hand everything else to the existing
 *  canonical DSI/ISI transactions.  Design: docs/newworld-boot/I1621-TRANSLATION-DESIGN.md
 *  §4.1 and §6 S3; plan: #1621 "S3 implementation plan".
 *  WHY (plain).  Every lane has served a translated access at "logical == physical".  Where
 *  the Mac's own page map says otherwise the store lands on the wrong frame (#2288: one such
 *  store clobbered the NanoKernel's DSI handler).  This makes the interpreter ask the Mac's
 *  map instead of guessing.
 *
 *  Deliberate limits (widening any of them is a later PR, not a tweak):
 *   - CPU thread only.  Every entry point except the flags must be called on the CPU thread
 *     inside an execute() scope (the snapshot provider refuses otherwise).
 *   - PR1 is VM-OFF and INTERPRETER-ONLY: the arming interlock (ppc-execute.cpp
 *     ns_xlate_try_arm and main_unix.cpp ns_xlate_prepare) refuses the legacy JIT, the ijit,
 *     the #1882 NK split, EDP redirect and S1a, and a VM-shadow publish fail-stops.
 *   - Apertures (§2.4 emulator-invented regions) are never translated: an EA inside one is
 *     answered GUEST_XLATE_APERTURE and the caller keeps its existing route.
 *   - The adapter never serves a PA outside the registered RAM geometry; such a translation
 *     is GUEST_XLATE_UNSERVED and the caller must use the canonical transaction, which owns
 *     ROM/MMIO endpoints and the precise fault.
 */
#ifndef GUEST_XLATE_H
#define GUEST_XLATE_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#include "guest_tlb.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Set once, before any guest code, when NS_M18_XLATE=1 passed the static (environment)
 * interlock and the host low-memory alias was prepared (main_unix.cpp).  It keeps the PML
 * shadow notifications on (pml_live_notify_* gates) and routes the lanes to the lazy arm.
 * Zero on every default run: the hot-path cost is one load of this word. */
extern volatile uint32_t ns_xlate_requested;
/* Set once, on the CPU thread, at the first MSR[DR]=1 or [IR]=1 access after the runtime
 * interlock admitted (ppc-execute.cpp ns_xlate_try_arm). Cleared only at the same-process
 * machine restart boundary, after the old CPU has unwound. */
extern volatile uint32_t ns_xlate_armed;
/* #2927 C4: the "rom-area" aperture exactly as ns_xlate_try_arm registered it (ppc-execute.cpp),
 * written once, on the CPU thread, before ns_xlate_armed is set; size 0 = not registered.
 * Read by the JIT's jump cache (ppc-jit.cpp jit_indirect_lookup_site_ok) to admit RAM-source
 * probes only into a range this aperture covers.  Apertures are never removed. */
extern uint32_t ns_xlate_rom_area_base, ns_xlate_rom_area_size;
/* #2871: clear a startup request before guest execution (ppc-execute.cpp). */
void ns_xlate_withdraw_before_execution(const char *why);

typedef enum guest_xlate_status {
	GUEST_XLATE_OK = 0,      /* served: *out_host is NATMEM-view host bytes of the whole span */
	GUEST_XLATE_APERTURE,    /* emulator-invented region: the caller's existing route stands */
	GUEST_XLATE_STRADDLE,    /* the span crosses a 4 KiB page: the composite path decides */
	GUEST_XLATE_FAULT,       /* the guest must take a DSI/ISI: the canonical path delivers it */
	GUEST_XLATE_UNSERVED,    /* direct-store, backend failure, real mode, or PA not in RAM */
	GUEST_XLATE_STATUS_COUNT
} guest_xlate_status_t;

/* Reset the TLB and begin serving this boot, provided RAM geometry is valid. */
bool guest_xlate_arm(void);
/* Stop serving the old boot and invalidate translations. Keep registered apertures. */
void guest_xlate_reset_boot(void);
/* Read-only boot diagnostic. The adapter's latch is distinct from ns_xlate_armed. */
bool guest_xlate_adapter_ready(void);
/* Register a §2.4 aperture; base/size are rounded out to 4 KiB.  Returns the index or -1. */
int guest_xlate_add_aperture(const char *name, uint32_t base, uint32_t size);
/* Register a miss-only fallback aperture; BAT/HTAB mappings and protection faults still
 * translate cleanly and only TRANSLATION_MISS falls back flat when `admit(opaque, ea)` is
 * true.  Never cached permanently in JIT tables. */
int guest_xlate_add_fallback_aperture(const char *name, uint32_t base, uint32_t size,
                                      guest_tlb_aperture_fallback_fn admit, void *opaque);
/* True when `ea` lies in a registered eager aperture (counts the hit). */
bool guest_xlate_is_aperture(uint32_t ea);
/* Non-counting test whether `ea` lies in an eager (pre-walk) aperture. */
bool guest_xlate_is_eager_aperture(uint32_t ea);
/* True when `ea` lies in a fallback aperture whose predicate currently admits it. */
bool guest_xlate_is_fallback_admitted(uint32_t ea);

/* Data access by an instruction with MSR `msr` (DR must be 1).  Lookup, then fill on a miss;
 * a fill sets R (and C for a store) through the atomic PTE CAS.  On OK, out_host and out_pa
 * name the frame; on FAULT, out_fault_bits receives the DSISR the walk computed (evidence only:
 * the canonical transaction recomputes it). */
guest_xlate_status_t guest_xlate_data(uint32_t ea, uint32_t width, bool write, uint32_t msr,
                                      uint8_t **out_host, uint32_t *out_pa,
                                      uint32_t *out_fault_bits);
/* The served host pointer for an access guest_xlate_data() just answered OK.  Peeks the
 * READ table (a write fill also installs the read entry), never fills and never counts.
 * NULL means no entry: the caller must treat that as a broken invariant, not as "flat". */
uint8_t *guest_xlate_served_host(uint32_t ea, uint32_t width, uint32_t msr);
/* Instruction fetch with MSR `msr` (IR must be 1).  OK sets *out_word (big-endian decoded). */
guest_xlate_status_t guest_xlate_fetch(uint32_t pc, uint32_t msr, uint32_t *out_word,
                                       uint32_t *out_pa);
/* The translation half of guest_xlate_fetch(), for the decode-cache lookup check: the same
 * aperture rule, TLB lookup and fill (so the same R bit and the same ISI verdict), but no
 * instruction word is read and the fetch[] counters are not touched (the caller counts).  OK
 * is returned only for a frame guest_xlate_fetch() could read a word from (RAM or ROM, not
 * MMIO); otherwise the fill is forgotten and UNSERVED returned.  A FAULT here is walked
 * again by the uncached fetch that delivers it, so tlb faults_f counts it twice. */
guest_xlate_status_t guest_xlate_fetch_pa(uint32_t pc, uint32_t msr, uint32_t *out_pa);

/* §2.3: the no-fault HLE resolver for a host access made inside an EmulOp/native-op handler
 * for a DR=1 caller.  `page_list` is the emulator's NanoKernel FlatPageList decoder.  Returns
 * the library status; *out_host is set only for a served status (TLB, MAP, PAGE_LIST, REAL). */
guest_tlb_resolve_status_t guest_xlate_hle_resolve(uint32_t ea, bool write,
                                                   guest_tlb_page_list_fn page_list,
                                                   uint8_t **out_host, uint32_t *out_pa);

/* tlbie (31/306): every entry with the same page index, in every table. */
void guest_xlate_invalidate_page(uint32_t ea);
/* tlbia, mtsdr1, host HTAB/BAT writers.  `why` names the source for
 * the receipt's per-cause counter (a static string). */
void guest_xlate_flush_all(const char *why);
/* mtsr/mtsrin: flush only PTE-backed entries in segment sr_idx (0..15). */
void guest_xlate_flush_segment(uint32_t sr_idx);
/* mtspr IBAT/DBAT: flush only the affected side (DBAT -> READ/WRITE, IBAT -> FETCH)
 * and only entries matching the old or new valid BATU EA range. */
void guest_xlate_flush_bat(bool is_dbat, uint32_t old_batu, uint32_t new_batu);

/* B-prime (#2847 E1) legacy-JIT lane: a direct-mapped mirror of granted data translations,
 * [0] = loads, [1] = stores, indexed by EA bits 12..21.  tag = EA page | PR<<1 | valid;
 * base = host address of the frame minus the EA, so generated code forms [base + EA].
 * Filled only by ns_xlate_jit_miss after guest_xlate_data answered OK; cleared on every
 * flush, tlbia and tlbie.  Layout is read by generated code: do not reorder. */
#define NS_XLATE_JIT_TLB_ENTRIES 1024u
typedef struct ns_xlate_jit_tlb_entry {
	uint32_t tag;
	uint32_t ftag;   /* WP6 fast-hit tag, see ns_xlate_jit_ftag (was padding before #3174 WP6) */
	uint64_t base;
} ns_xlate_jit_tlb_entry_t;
extern ns_xlate_jit_tlb_entry_t ns_xlate_jit_tlb[2][NS_XLATE_JIT_TLB_ENTRIES];
/* 16-bit segment occupancy mask for ns_xlate_jit_tlb (bit s set on put for ea>>28; cleared on
 * full clear or after an exhaustive scan of segment s confirms none remain). */
extern uint16_t ns_xlate_jit_tlb_seg_mask;

/* #3174 WP6 (NS_JIT_XLATE_FAST_HIT) + #15 (NS_JIT_XLATE_FAST_TIGHT): the second tag the
 * shortened hit path compares.
 *   ftag = EA page | (base ? 0xffe : 0xdfe) | MSR[PR]
 * Bit 9 is 1 for RAM (base != 0) and 0 for aperture/MMIO (base == 0), so a valid aperture
 * lookup misses the hot CBNZ with (comparator ^ ftag) == 0x200 and routes straight to
 * keep_route in miss:/cold_miss: without a hot CBZ X10 or ns_xlate_jit_fill call.
 * WHY (technical): the fast hit path builds its comparator as
 *   ((EA + width - 1) | 0xfff) with bit 0 replaced by MSR[PR]  (ADD, ORR, BFXIL)
 * and compares it with EOR+CBNZ, so the page-straddle check, the privilege check and the
 * validity check are one compare, and no instruction on the hit path writes NZCV.  With the old
 * tag (page | PR<<1 | 1) the same comparator needs a fourth instruction.  Validity: a cleared
 * entry has ftag 0, and every comparator has bits 1..11 set, so a cleared entry can never
 * match (the compare fails closed after a flush).  Straddle: the comparator's page is the page
 * of the LAST byte; an entry in slot s always holds a page whose bits 12..21 equal s (the writer
 * below indexes by the same EA it tags), and the next page differs from it in bit 12, so an
 * access that runs into the next page never matches.
 * WHY (plain): one compare answers "is this the right page, for this privilege level, and does
 * the access stay inside it", and an emptied entry always answers no.
 * INVARIANT: every write of a valid entry goes through ns_xlate_jit_tlb_put, which writes tag
 * and ftag from the same (ea, msr), so the two tags always agree.  The only other writer is the
 * whole-table memset clear (both tags 0).  NOT established here: anything about the guest's page
 * table; an entry is only as current as the last flush. */
static inline uint32_t ns_xlate_jit_ftag(uint32_t ea, uint32_t msr, uint64_t base)
{
	return (ea & 0xfffff000u) | (base ? 0xffeu : 0xdfeu) | ((msr >> 14) & 1u);
}
static inline void ns_xlate_jit_tlb_put(unsigned table, uint32_t ea, uint32_t msr, uint64_t base)
{
	ns_xlate_jit_tlb_entry_t *e = &ns_xlate_jit_tlb[table][(ea >> 12) & (NS_XLATE_JIT_TLB_ENTRIES - 1u)];
	e->base = base;
	e->tag = (ea & 0xfffff000u) | ((msr & 0x4000u) ? 0x2u : 0x0u) | 0x1u;
	e->ftag = ns_xlate_jit_ftag(ea, msr, base);
	ns_xlate_jit_tlb_seg_mask |= (uint16_t)(1u << (ea >> 28));
}
/* Selective mirror clear helpers (always zero tag, ftag and base together so emit_xlate_fast_hit
 * and the legacy overlay stay in lockstep).  Kept here so run-xlate-fast-hit.py's source pin
 * forbids ad-hoc field writes inside src/kpx_cpu/. */
static inline void ns_xlate_jit_tlb_clear_page(uint32_t ea)
{
	/* Architectural tlbie matches EA[4:19] (0x0ffff000) across all 16 segments and both PR
	 * states.  Because NS_XLATE_JIT_TLB_ENTRIES (1024) is a power of two <= 65536, every
	 * matching entry lives in this single slot. */
	const uint32_t slot = (ea >> 12) & (NS_XLATE_JIT_TLB_ENTRIES - 1u);
	const uint32_t page_idx = ea & 0x0ffff000u;
	for (unsigned t = 0; t < 2u; ++t) {
		ns_xlate_jit_tlb_entry_t *e = &ns_xlate_jit_tlb[t][slot];
		if ((e->tag != 0 && (e->tag & 0x0ffff000u) == page_idx) ||
		    (e->ftag != 0 && (e->ftag & 0x0ffff000u) == page_idx)) {
			e->tag = 0;
			e->ftag = 0;
			e->base = 0;
		}
	}
}
static inline void ns_xlate_jit_tlb_clear_segment(uint32_t sr_idx)
{
	if (sr_idx >= 16u)
		return;
	const uint16_t bit = (uint16_t)(1u << sr_idx);
	if ((ns_xlate_jit_tlb_seg_mask & bit) == 0)
		return;
	for (unsigned t = 0; t < 2u; ++t) {
		ns_xlate_jit_tlb_entry_t *tbl = ns_xlate_jit_tlb[t];
		for (uint32_t i = 0; i < NS_XLATE_JIT_TLB_ENTRIES; ++i) {
			if ((tbl[i].tag != 0 && (tbl[i].tag >> 28) == sr_idx) ||
			    (tbl[i].ftag != 0 && (tbl[i].ftag >> 28) == sr_idx)) {
				tbl[i].tag = 0;
				tbl[i].ftag = 0;
				tbl[i].base = 0;
			}
		}
	}
	ns_xlate_jit_tlb_seg_mask &= (uint16_t)~bit;
}
static inline void ns_xlate_jit_tlb_clear_bat_one(uint32_t batu)
{
	if ((batu & 3u) == 0)
		return;
	const uint32_t seg = batu >> 28;
	const uint16_t bit = (uint16_t)(1u << seg);
	if ((ns_xlate_jit_tlb_seg_mask & bit) == 0)
		return;
	const uint32_t bl = (batu >> 2) & 0x7ffu;
	const uint32_t hmask = (bl << 17) | 0x1ffffu;
	const uint32_t bepi = (batu & 0xfffe0000u) & ~hmask;
	const bool contiguous = (bl & (bl + 1u)) == 0;
	const uint32_t pages = (bl + 1u) * 32u;
	if (contiguous && pages < NS_XLATE_JIT_TLB_ENTRIES) {
		const uint32_t start = (bepi >> 12) & (NS_XLATE_JIT_TLB_ENTRIES - 1u);
		for (uint32_t p = 0; p < pages; ++p) {
			const uint32_t slot = (start + p) & (NS_XLATE_JIT_TLB_ENTRIES - 1u);
			for (unsigned t = 0; t < 2u; ++t) {
				ns_xlate_jit_tlb_entry_t *e = &ns_xlate_jit_tlb[t][slot];
				if ((e->tag != 0 && (e->tag & ~hmask) == bepi) ||
				    (e->ftag != 0 && (e->ftag & ~hmask) == bepi)) {
					e->tag = 0;
					e->ftag = 0;
					e->base = 0;
				}
			}
		}
		return;
	}
	bool seg_any_left = false;
	for (unsigned t = 0; t < 2u; ++t) {
		ns_xlate_jit_tlb_entry_t *tbl = ns_xlate_jit_tlb[t];
		for (uint32_t i = 0; i < NS_XLATE_JIT_TLB_ENTRIES; ++i) {
			const uint32_t tag = tbl[i].tag;
			const uint32_t ftag = tbl[i].ftag;
			if ((tag != 0 && (tag & ~hmask) == bepi) ||
			    (ftag != 0 && (ftag & ~hmask) == bepi)) {
				tbl[i].tag = 0;
				tbl[i].ftag = 0;
				tbl[i].base = 0;
			} else if ((tag != 0 && (tag >> 28) == seg) ||
			           (ftag != 0 && (ftag >> 28) == seg)) {
				seg_any_left = true;
			}
		}
	}
	if (!seg_any_left)
		ns_xlate_jit_tlb_seg_mask &= (uint16_t)~bit;
}
static inline void ns_xlate_jit_tlb_clear_bat_range(uint32_t old_batu, uint32_t new_batu)
{
	ns_xlate_jit_tlb_clear_bat_one(old_batu);
	if (new_batu != old_batu)
		ns_xlate_jit_tlb_clear_bat_one(new_batu);
}
int ns_xlate_jit_fetch_class(uint32_t pc, uint32_t msr, uint32_t *key, const uint8_t **host);
void ppc_jit_aarch64_xlate_prepare(uint32_t pc, uint32_t key, const uint8_t *host_page);
/* P1: prepare() plus the dispatch lookup in one probe.  Returns the block's entry when a
 * complete block at pc carries `key` (then prepare/done are NOT needed); otherwise does
 * exactly what prepare() does and returns NULL (the caller compiles, then calls done()). */
typedef void (*ns_xl_entry_fn)(void);
ns_xl_entry_fn ppc_jit_aarch64_xlate_lookup(uint32_t pc, uint32_t key, const uint8_t *host_page);
void ppc_jit_aarch64_xlate_done(uint32_t pc, uint32_t key);

/* Counters for the exit receipt. */
typedef struct guest_xlate_counts {
	uint64_t data[2][GUEST_XLATE_STATUS_COUNT];   /* [write] */
	uint64_t fetch[GUEST_XLATE_STATUS_COUNT];
	uint64_t served_peek_miss;
	uint64_t flush_mtsr, flush_sdr1, flush_bat, flush_tlbia, flush_host_bat, flush_other;
	uint64_t tlbie;
	uint64_t hle[GUEST_TLB_RESOLVE_REFUSED_OTHER + 1];
} guest_xlate_counts_t;
void guest_xlate_get_counts(guest_xlate_counts_t *out);
/* The library's own statistics (hits/misses/fills/faults/R-C updates). */
void guest_xlate_get_tlb_stats(guest_tlb_stats_t *out);
/* Print the apertures and their hit counts, one line each, with `prefix`. */
void guest_xlate_report_apertures(FILE *out, const char *prefix);

/* ---- emulator glue (defined in ppc-execute.cpp; emulator binary only) -------------- */
/* Flush on a guest/host mapping change; no-op unless armed.  `why`: a static string. */
void ns_xlate_flush(const char *why);
/* Segment-scoped flush on mtsr/mtsrin; no-op unless armed. */
void ns_xlate_flush_segment(uint32_t sr_idx);
/* Side- and range-scoped flush on mtspr IBAT/DBAT; no-op unless armed or both BATUs invalid. */
void ns_xlate_flush_bat(bool is_dbat, uint32_t old_batu, uint32_t new_batu);
/* CPU thread only. A Stage 6 publication changes a JIT data-aperture
 * answer, with no change to architectural translation or fetch. */
void ns_xlate_edp_route_changed(void);
/* Called only at a same-process machine restart, between CPU owners. */
void ns_xlate_reset_boot(void);
/* Runtime half of the interlock, at the first MSR[DR]=1/[IR]=1 access.  True once armed. */
bool ns_xlate_try_arm(uint32_t msr, uint32_t pc, const char *lane);
uint64_t ns_xlate_pre_sdr1_defer_count(void);
/* Stops the run with an [XLATE] FAIL-STOP receipt; never returns. */
void ns_xlate_fail_stop(const char *why);
/* The single reader of the NS_M18_XLATE environment value (latched; NULL when unset). */
const char *ns_xlate_env(void);
void ns_xlate_register_report(void);
/* #1621 S3 review gap 4: an icbi/isync invalidation while armed (ppc-cpu.cpp
 * invalidate_cache_range): evict the JIT at the translated frame(s) and their arena alias,
 * and return those pages (<= cap) for the caller's decode-cache clear.  CPU thread only. */
unsigned ns_xlate_icbi_cross_alias(uint32_t start, uint32_t end, uint32_t msr,
                                   uint32_t *out, unsigned cap);
/* The CPU frame for a low EA disagrees with the host's static view: activate the S1a
 * alias now or fail-stop (s1_lowmem_view.h xlate_low_consistent). */
void ns_xlate_low_disagree(uint32_t ea, uint32_t pa, const char *lane);
/* HLE handler scope (sheepshaver_glue.cpp entries; ppc-cpu.cpp execute() suspends it). */
extern volatile uint32_t ns_xlate_hle_scope;
uint32_t ns_xlate_hle_scope_enter(uint32_t trapping_msr);
void ns_xlate_hle_scope_leave(uint32_t token);
uint32_t ns_xlate_hle_scope_suspend(void);
void ns_xlate_hle_scope_resume(uint32_t prev);

#ifdef __cplusplus
}
#endif

#endif /* GUEST_XLATE_H */
