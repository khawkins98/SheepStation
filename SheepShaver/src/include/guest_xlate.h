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
/* #36 Wave 3 W3-B2: rollback knob NS_XLATE_CTLB_4WAY (default 1 = 4-way data C-TLB). */
bool guest_xlate_ctlb_4way_enabled(void);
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
/* Strictly non-mutating 1- or 2-page mapped-RAM validation (Round 3 Track 3.4).
 * Walks page0 [ea, ea+len0) and, if straddling 4 KiB, page1 [page1, page1+len1) via
 * paged_mmu_walk_data(..., write, xlate_read_be32, nullptr, &walk) with ZERO PTE R/C
 * mutation, ZERO TLB lookup/insertion, and ZERO counter updates. Rejects apertures,
 * MMIO, cross-extent spans, protection violations, nonresident pages, and S1a
 * inconsistencies. Returns GUEST_XLATE_OK iff every covered page is valid mapped RAM. */
guest_xlate_status_t guest_xlate_probe_ram_nopte_mutate(
	uint32_t ea, uint32_t width, bool write, uint32_t msr,
	bool s1_low_armed, uint32_t static_low_end,
	uint32_t *out_pa0, uint32_t *out_pa1);
/* Only after a successful interpreter data grant disagrees with the active
 * kernel low alias. Revalidate the foreign LE mapping without changing it. */
bool guest_xlate_foreign_low_matches(uint32_t pc, uint32_t ea, uint32_t width,
                                     bool write, uint32_t msr, uint32_t pa, uint8_t *host);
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

/* B-prime (#2847 E1) legacy-JIT lane + #36 Item 10.2b (asymmetric 2048/512 mirror,
 * informed by Item 10.2 4096/4096 retrospective and Dolphin/Ptolemy software-TLB idioms):
 * direct-mapped mirror of granted data translations split into 2048 load entries (32 KiB,
 * 8 MiB span, EA bits 12..22) and 512 store entries (8 KiB, 2 MiB span, EA bits 12..20),
 * 40 KiB total (-88 KiB L1D pressure vs 4096/4096).  Contiguous in one 4 KiB-aligned struct
 * so generated code hoists ld via ADRP X13 and derives st via ADD X14, X13, #0x8000 (also
 * 4 KiB-aligned for standalone ADRP).  tag = EA page | PR<<1 | valid; base = host address
 * of the frame minus EA, so generated code forms [base + EA].  Filled only by
 * ns_xlate_jit_leaf_fill / ns_xlate_jit_miss after translation OK; cleared on every flush,
 * mtsr, bat, tlbia and tlbie.  Layout is read by generated code: do not reorder. */
#define NS_XLATE_JIT_TLB_LD_ENTRIES 2048u
#define NS_XLATE_JIT_TLB_ST_ENTRIES 512u
#define NS_XLATE_JIT_TLB_LD_WORDS   (NS_XLATE_JIT_TLB_LD_ENTRIES / 64u)
#define NS_XLATE_JIT_TLB_ST_WORDS   (NS_XLATE_JIT_TLB_ST_ENTRIES / 64u)
typedef struct ns_xlate_jit_tlb_entry {
	uint32_t tag;
	uint32_t ftag;   /* WP6 fast-hit tag, see ns_xlate_jit_ftag (was padding before #3174 WP6) */
	uint64_t base;
} ns_xlate_jit_tlb_entry_t;
typedef struct ns_xlate_jit_tlb_tables {
	ns_xlate_jit_tlb_entry_t ld[NS_XLATE_JIT_TLB_LD_ENTRIES];
	ns_xlate_jit_tlb_entry_t st[NS_XLATE_JIT_TLB_ST_ENTRIES];
} ns_xlate_jit_tlb_tables_t;
/* Two-level per-segment occupancy bitmaps for O(populated) mtsr / DBAT clears (#36 Item 10.2b):
 * ld_wmask[seg] / st_wmask[seg] hold 1 bit per 64-slot word in ld_bmp[seg] / st_bmp[seg].
 * Conservative superset (tlbie does not need to clear bits; put sets, clear_segment/bat/meta
 * exhaustively prune). */
typedef struct ns_xlate_jit_tlb_meta {
	uint64_t ld_wmask[16];
	uint64_t st_wmask[16];
	uint64_t ld_bmp[16][NS_XLATE_JIT_TLB_LD_WORDS];
	uint64_t st_bmp[16][NS_XLATE_JIT_TLB_ST_WORDS];
} ns_xlate_jit_tlb_meta_t;
extern ns_xlate_jit_tlb_tables_t ns_xlate_jit_tlb;
/* 16-bit segment occupancy mask for ns_xlate_jit_tlb (bit s set on put for ea>>28; cleared on
 * full clear or after an exhaustive walk of segment s confirms none remain). */
extern uint16_t ns_xlate_jit_tlb_seg_mask;
extern ns_xlate_jit_tlb_meta_t ns_xlate_jit_tlb_meta;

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
 * of the LAST byte; an entry in slot s always holds a page whose indexed bits equal s (the
 * writer below indexes by the same EA it tags), and the next page differs from it in bit 12,
 * so an access that runs into the next page never matches.
 * WHY (plain): one compare answers "is this the right page, for this privilege level, and does
 * the access stay inside it", and an emptied entry always answers no.
 * INVARIANT: every write of a valid entry goes through ns_xlate_jit_tlb_put, which writes tag
 * and ftag from the same (ea, msr) and records the slot in ns_xlate_jit_tlb_meta, so the two
 * tags and occupancy bitmaps always agree.  The only other writer is the whole-table memset
 * clear (both tags 0 + ns_xlate_jit_tlb_clear_meta).  NOT established here: anything about the
 * guest's page table; an entry is only as current as the last flush. */
static inline __attribute__((always_inline)) uint32_t ns_xlate_jit_ftag(uint32_t ea, uint32_t msr, uint64_t base)
{
	return (ea & 0xfffff000u) | (base ? 0xffeu : 0xdfeu) | ((msr >> 14) & 1u);
}
__attribute__((always_inline)) static inline void ns_xlate_jit_tlb_put(unsigned table, uint32_t ea, uint32_t msr, uint64_t base)
{
	const uint32_t seg = ea >> 28;
	ns_xlate_jit_tlb_entry_t *e;
	if (table == 0u) {
		const uint32_t slot = (ea >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u);
		const uint32_t word = slot >> 6;
		e = &ns_xlate_jit_tlb.ld[slot];
		ns_xlate_jit_tlb_meta.ld_bmp[seg][word] |= UINT64_C(1) << (slot & 63u);
		ns_xlate_jit_tlb_meta.ld_wmask[seg] |= UINT64_C(1) << word;
	} else {
		const uint32_t slot = (ea >> 12) & (NS_XLATE_JIT_TLB_ST_ENTRIES - 1u);
		const uint32_t word = slot >> 6;
		e = &ns_xlate_jit_tlb.st[slot];
		ns_xlate_jit_tlb_meta.st_bmp[seg][word] |= UINT64_C(1) << (slot & 63u);
		ns_xlate_jit_tlb_meta.st_wmask[seg] |= UINT64_C(1) << word;
	}
	e->base = base;
	e->tag = (ea & 0xfffff000u) | ((msr & 0x4000u) ? 0x2u : 0x0u) | 0x1u;
	e->ftag = ns_xlate_jit_ftag(ea, msr, base);
	ns_xlate_jit_tlb_seg_mask |= (uint16_t)(1u << seg);
}
static inline void ns_xlate_jit_tlb_clear_meta(void)
{
	ns_xlate_jit_tlb_seg_mask = 0;
	for (uint32_t s = 0; s < 16u; ++s) {
		uint64_t wm = ns_xlate_jit_tlb_meta.ld_wmask[s];
		ns_xlate_jit_tlb_meta.ld_wmask[s] = 0;
		while (wm != 0) {
			const unsigned w = (unsigned)__builtin_ctzll(wm);
			wm &= wm - 1u;
			ns_xlate_jit_tlb_meta.ld_bmp[s][w] = 0;
		}
		wm = ns_xlate_jit_tlb_meta.st_wmask[s];
		ns_xlate_jit_tlb_meta.st_wmask[s] = 0;
		while (wm != 0) {
			const unsigned w = (unsigned)__builtin_ctzll(wm);
			wm &= wm - 1u;
			ns_xlate_jit_tlb_meta.st_bmp[s][w] = 0;
		}
	}
}
/* Selective mirror clear helpers (always zero tag, ftag and base together so emit_xlate_fast_hit
 * and the legacy overlay stay in lockstep).  Kept here so run-xlate-fast-hit.py's source pin
 * forbids ad-hoc field writes inside src/kpx_cpu/. */
static inline void ns_xlate_jit_tlb_clear_page(uint32_t ea)
{
	/* Architectural tlbie matches EA[4:19] (0x0ffff000) across all 16 segments and both PR
	 * states.  Because LD (2048) and ST (512) sizes are powers of two <= 65536, every
	 * matching entry lives in one O(1) slot per table. */
	const uint32_t page_idx = ea & 0x0ffff000u;
	ns_xlate_jit_tlb_entry_t *e_ld = &ns_xlate_jit_tlb.ld[(ea >> 12) & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)];
	if ((e_ld->tag != 0 && (e_ld->tag & 0x0ffff000u) == page_idx) ||
	    (e_ld->ftag != 0 && (e_ld->ftag & 0x0ffff000u) == page_idx)) {
		e_ld->tag = 0;
		e_ld->ftag = 0;
		e_ld->base = 0;
	}
	ns_xlate_jit_tlb_entry_t *e_st = &ns_xlate_jit_tlb.st[(ea >> 12) & (NS_XLATE_JIT_TLB_ST_ENTRIES - 1u)];
	if ((e_st->tag != 0 && (e_st->tag & 0x0ffff000u) == page_idx) ||
	    (e_st->ftag != 0 && (e_st->ftag & 0x0ffff000u) == page_idx)) {
		e_st->tag = 0;
		e_st->ftag = 0;
		e_st->base = 0;
	}
}
static inline void ns_xlate_jit_tlb_clear_segment(uint32_t sr_idx)
{
	if (sr_idx >= 16u)
		return;
	const uint16_t bit = (uint16_t)(1u << sr_idx);
	if ((ns_xlate_jit_tlb_seg_mask & bit) == 0)
		return;
	/* O(populated in segment) clear via two-level occupancy bitmap (#36 Item 10.2b):
	 * prevents mtsr storms (~273k clears) from scanning all 2560 entries (40 KiB). */
	uint64_t wm = ns_xlate_jit_tlb_meta.ld_wmask[sr_idx];
	ns_xlate_jit_tlb_meta.ld_wmask[sr_idx] = 0;
	while (wm != 0) {
		const unsigned w = (unsigned)__builtin_ctzll(wm);
		wm &= wm - 1u;
		uint64_t bits = ns_xlate_jit_tlb_meta.ld_bmp[sr_idx][w];
		ns_xlate_jit_tlb_meta.ld_bmp[sr_idx][w] = 0;
		while (bits != 0) {
			const unsigned b = (unsigned)__builtin_ctzll(bits);
			bits &= bits - 1u;
			ns_xlate_jit_tlb_entry_t *e = &ns_xlate_jit_tlb.ld[(w << 6) | b];
			if ((e->tag != 0 && (e->tag >> 28) == sr_idx) ||
			    (e->ftag != 0 && (e->ftag >> 28) == sr_idx)) {
				e->tag = 0;
				e->ftag = 0;
				e->base = 0;
			}
		}
	}
	wm = ns_xlate_jit_tlb_meta.st_wmask[sr_idx];
	ns_xlate_jit_tlb_meta.st_wmask[sr_idx] = 0;
	while (wm != 0) {
		const unsigned w = (unsigned)__builtin_ctzll(wm);
		wm &= wm - 1u;
		uint64_t bits = ns_xlate_jit_tlb_meta.st_bmp[sr_idx][w];
		ns_xlate_jit_tlb_meta.st_bmp[sr_idx][w] = 0;
		while (bits != 0) {
			const unsigned b = (unsigned)__builtin_ctzll(bits);
			bits &= bits - 1u;
			ns_xlate_jit_tlb_entry_t *e = &ns_xlate_jit_tlb.st[(w << 6) | b];
			if ((e->tag != 0 && (e->tag >> 28) == sr_idx) ||
			    (e->ftag != 0 && (e->ftag >> 28) == sr_idx)) {
				e->tag = 0;
				e->ftag = 0;
				e->base = 0;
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
	/* Every PowerPC BAT lies strictly inside one 256 MiB segment (seg = batu >> 28 because
	 * ~hmask always retains bits 31..28).  Walking the segment's two-level occupancy bitmap
	 * is O(populated in segment) for all BAT sizes (128 KiB..256 MiB, contiguous or not). */
	uint64_t wm = ns_xlate_jit_tlb_meta.ld_wmask[seg];
	uint64_t new_ld_wm = 0;
	while (wm != 0) {
		const unsigned w = (unsigned)__builtin_ctzll(wm);
		wm &= wm - 1u;
		uint64_t bits = ns_xlate_jit_tlb_meta.ld_bmp[seg][w];
		uint64_t keep = 0;
		while (bits != 0) {
			const unsigned b = (unsigned)__builtin_ctzll(bits);
			bits &= bits - 1u;
			ns_xlate_jit_tlb_entry_t *e = &ns_xlate_jit_tlb.ld[(w << 6) | b];
			const uint32_t tag = e->tag;
			const uint32_t ftag = e->ftag;
			if ((tag != 0 && (tag & ~hmask) == bepi) ||
			    (ftag != 0 && (ftag & ~hmask) == bepi)) {
				e->tag = 0;
				e->ftag = 0;
				e->base = 0;
			} else if ((tag != 0 && (tag >> 28) == seg) ||
			           (ftag != 0 && (ftag >> 28) == seg)) {
				keep |= UINT64_C(1) << b;
			}
		}
		ns_xlate_jit_tlb_meta.ld_bmp[seg][w] = keep;
		if (keep != 0)
			new_ld_wm |= UINT64_C(1) << w;
	}
	ns_xlate_jit_tlb_meta.ld_wmask[seg] = new_ld_wm;

	wm = ns_xlate_jit_tlb_meta.st_wmask[seg];
	uint64_t new_st_wm = 0;
	while (wm != 0) {
		const unsigned w = (unsigned)__builtin_ctzll(wm);
		wm &= wm - 1u;
		uint64_t bits = ns_xlate_jit_tlb_meta.st_bmp[seg][w];
		uint64_t keep = 0;
		while (bits != 0) {
			const unsigned b = (unsigned)__builtin_ctzll(bits);
			bits &= bits - 1u;
			ns_xlate_jit_tlb_entry_t *e = &ns_xlate_jit_tlb.st[(w << 6) | b];
			const uint32_t tag = e->tag;
			const uint32_t ftag = e->ftag;
			if ((tag != 0 && (tag & ~hmask) == bepi) ||
			    (ftag != 0 && (ftag & ~hmask) == bepi)) {
				e->tag = 0;
				e->ftag = 0;
				e->base = 0;
			} else if ((tag != 0 && (tag >> 28) == seg) ||
			           (ftag != 0 && (ftag >> 28) == seg)) {
				keep |= UINT64_C(1) << b;
			}
		}
		ns_xlate_jit_tlb_meta.st_bmp[seg][w] = keep;
		if (keep != 0)
			new_st_wm |= UINT64_C(1) << w;
	}
	ns_xlate_jit_tlb_meta.st_wmask[seg] = new_st_wm;

	if (new_ld_wm == 0 && new_st_wm == 0)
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
/* nk_kdp_identity.h late reconciliation: apply the SDR1 handler's relocation
 * consequences (EDP-frame fail-stop, InfoRecord alias re-point) once the
 * identity moved outside an SDR1 write.  No-op unless one is pending. */
void ns_nk_identity_apply_late_relocation(void);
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

/* ---- #36 Item 10.2b: 2-tier -mgeneral-regs-only leaf fast-fill ABI -------------------
 * Published by guest_data_mmu_live.cpp and ppc-execute.cpp and consumed ONLY by the
 * dedicated -mgeneral-regs-only TU (ns_xlate_jit_leaf.c) so Tier-1 C-TLB hit -> JIT-TLB
 * fill executes with ZERO extern calls and ZERO FP/SIMD/FPCR/FPSR instructions. */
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

extern ns_xlate_leaf_geo_t ns_xlate_leaf_geo_state;
extern guest_tlb_t *const ns_xlate_leaf_tlb_ptr;
extern guest_xlate_counts_t *const ns_xlate_leaf_counts_ptr;
extern const bool *const ns_xlate_leaf_ready_ptr;
extern uint64_t *const ns_xlate_leaf_jit_miss_ptr;
extern uint64_t *const ns_xlate_leaf_jit_fill_ptr;
extern const uint64_t *const ns_xlate_leaf_mmio_fast_clear_lo_ptr;
extern void (**const ns_xlate_leaf_mmio_hook_slot_ptr)(void);
extern void (*const ns_xlate_leaf_expected_mmio_hook)(void);
extern const void *const *const ns_xlate_leaf_test_data_slot_ptr;
extern const uint32_t ns_xlate_leaf_msr_offset;

extern uint32_t ns_xlate_leaf_fastfill_armed;
extern uint64_t ns_xlate_leaf_hits;
extern uint64_t ns_xlate_leaf_fallbacks;
extern uint32_t ns_xlate_leaf_straddle_armed;
extern uint64_t ns_xlate_leaf_straddle_hits;
extern uint64_t ns_xlate_leaf_straddle_fallbacks;
uint64_t ns_xlate_jit_leaf_fill(uint32_t ea, uint32_t flags, const void *regs_ptr);

#ifdef __cplusplus
}
#endif

#endif /* GUEST_XLATE_H */
