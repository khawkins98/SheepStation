/*
 *  guest_tlb.h - #1621 S2: the software TLB core as a library (zero boots)
 *
 *  WHY (technical).  #1621's adopted design (docs/newworld-boot/I1621-TRANSLATION-DESIGN.md
 *  §4.1/§6 S2) translates every blue DR=1 access, and every IR=1 fetch, through the guest's
 *  LIVE architectural map: DBAT/IBAT first, then segment register + hashed PTE, with R/C set
 *  the way the hardware sets them, and a miss delivered as the guest's own DSI/ISI.  This
 *  file is that core with no emulator wiring: three direct-mapped tables (read, write,
 *  fetch), a fill that walks through the existing pure walkers in paged_mmu.h, explicit
 *  invalidation entry points, the no-fault effective-map resolver the host HLE needs
 *  (§2.3), and the §2.4 registry of emulator-invented apertures.
 *
 *  WHY (plain).  Today every lane serves a translated access at "logical address ==
 *  physical address".  Where the guest's map says otherwise, a store lands on the wrong
 *  frame; #2288 is one such store clobbering the NanoKernel's DSI handler.  This library
 *  answers "which frame does the guest's map name, and must the guest take a fault?" so
 *  later stages (S3 interpreter/ijit, S4 legacy JIT) can stop guessing.
 *
 *  What this library does NOT do (deliberate limits; widening any of them is a later stage):
 *   - It has no caller in the emulator.  S3 wires it in behind NS_M18_XLATE.
 *   - It does not decode tlbie/tlbia/tlbsync.  Those are dropped as illegal today
 *     (design §3.3, Q8).  Decoding them changes interpreter behaviour, so it lands with
 *     the first consumer (S3), which calls guest_tlb_invalidate_page()/flush_all().
 *   - It stores guest physical page numbers, not host pointers.  The inline JIT entry
 *     layout ("a host delta, 0 meaning miss") belongs to S4.
 *   - It does not read the NanoKernel's FlatPageList.  Only the HLE resolver consults a
 *     page-list callback, and only after the architectural walk misses (§2.1: the CPU
 *     lanes must take the DSI instead).
 *   - It is not thread-safe.  One instance belongs to one CPU thread; R/C updates go
 *     through the caller's compare-and-swap callback, which owns guest-memory atomicity.
 *     The CAS compares pte1 only: a concurrent writer that clears V in pte0 but leaves
 *     pte1 alone is not detected.  The contract therefore requires any host or device
 *     writer of the HTAB to call guest_tlb_flush_all(); the guest's own PTE edits are
 *     followed by tlbie, as the architecture requires.
 *   - R/C on faults follows our canonical lanes (MPC7400UM Table 5-8): a PTE-owned
 *     protection fault, and a Guarded fetch, set R; nothing sets C except a permitted
 *     store.  Matching them is the point (design §3.1: one page, one answer).
 */
#ifndef GUEST_TLB_H
#define GUEST_TLB_H

#include <stdint.h>
#include <stdbool.h>

#include "paged_mmu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 4-way set-associative for READ, WRITE, and FETCH, indexed by
 * (EA >> 12) & (GUEST_TLB_ENTRIES - 1).  Must be a power of two no larger than 65536:
 * tlbie names a page by EA[4:19] (16 bits) across ALL segments, and with this index
 * every entry sharing that page index lands in the same set.  4-way associativity
 * (16,384 entries = 64 MiB reach, matching Mac OS 9's ~12k-15k active PTE working set)
 * eliminates 16 MiB direct-mapped conflict thrashing (33.8M C-TLB misses in CINEBENCH
 * and 8.2M in MacBench) while fitting one 4-way set (48 B) inside a single 128 B Apple
 * Silicon cache line.  Prior art: Dolphin/Ptolemy set-associative software TLB designs. */
#define GUEST_TLB_ENTRIES 4096u
#define GUEST_TLB_DATA_WAYS 4u
#define GUEST_TLB_FETCH_WAYS 4u

typedef enum guest_tlb_kind {
	GUEST_TLB_READ = 0,
	GUEST_TLB_WRITE,
	GUEST_TLB_FETCH,
	GUEST_TLB_KIND_COUNT
} guest_tlb_kind_t;

typedef struct guest_tlb_entry {
	/* (EA & ~0xfff) | (MSR[PR] << 1) | valid.  MSR[PR] is in the tag because BAT Vs/Vp and
	 * the PTE key both depend on it; keying on it avoids flushing on every rfi/exception
	 * (the M-note warns pml_live_notify_msr fires on each of those). */
	uint32_t tag;
	uint32_t pa_page;     /* guest physical page base (low 12 bits zero) */
	uint8_t route;        /* GUEST_TLB_ROUTE_BAT or _PTE (used by guest_tlb_flush_segment and diagnostics) */
} guest_tlb_entry_t;

enum { GUEST_TLB_ROUTE_BAT = 1, GUEST_TLB_ROUTE_PTE = 2 };

typedef struct guest_tlb_stats {
	uint64_t hits[GUEST_TLB_KIND_COUNT];
	uint64_t misses[GUEST_TLB_KIND_COUNT];
	uint64_t fills[GUEST_TLB_KIND_COUNT];
	uint64_t faults[GUEST_TLB_KIND_COUNT];      /* fill returned DSI/ISI */
	uint64_t aperture_refusals;                 /* fill/resolve hit a §2.4 aperture */
	uint64_t rc_updates;                        /* successful R/C compare-and-swap */
	uint64_t rc_retries;                        /* CAS lost to a concurrent PTE change */
	uint64_t page_invalidations;
	uint64_t flushes;
	uint64_t fetch_evicts;                      /* 4-way FETCH set evictions that bumped fetch epoch */
	uint64_t data_evicts[2];                    /* READ/WRITE set evictions (all ways full) */
	uint64_t hle_page_list;                     /* resolver served from the page list */
	uint64_t hle_refused;                       /* resolver refused (nonresident etc.) */
	uint64_t hle_tlb_writes;                    /* resolver served write via WRITE TLB hit */
	uint64_t hle_map_writes;                    /* resolver served write via DBAT/PTE fill */
	uint64_t hle_page_list_reads;               /* resolver served read from the page list */
	uint64_t hle_page_list_writes;              /* resolver served write from the page list */
	uint64_t hle_page_list_dirty_updates;       /* FlatPageList descriptor dirty CAS succeeded */
	uint64_t hle_page_list_dirty_retries;       /* FlatPageList/PTE dirty CAS retried */
	uint64_t hle_page_list_dirty_inhtab;        /* dirty CAS also set R|C on linked HTAB PTE */
} guest_tlb_stats_t;

/* §2.4: regions the real machine does not have stay on their host backing.  Each is named
 * and counted, and an EA inside one is never translated or cached.  Ranges are EAs, and
 * must be 4 KiB aligned in base and size (entries cache whole pages). */
#define GUEST_TLB_MAX_APERTURES 16u

/* Fallback predicate consulted ONLY on a TRANSLATION_MISS for a miss-only aperture.
 * Returning true serves the EA flat as GUEST_TLB_FILL_APERTURE; returning false preserves
 * the guest's no-translation fault (e.g. VM demand-paging once logical RAM covers EA). */
typedef bool (*guest_tlb_aperture_fallback_fn)(void *opaque, uint32_t ea);

typedef struct guest_tlb_aperture {
	const char *name;     /* static string owned by the caller */
	uint32_t base;
	uint32_t size;        /* bytes; nonzero, base + size <= 2^32 */
	uint64_t hits;
	guest_tlb_aperture_fallback_fn fallback_admit; /* NULL = eager override before walk */
	void *fallback_opaque;
} guest_tlb_aperture_t;

typedef struct guest_tlb {
	guest_tlb_entry_t table[2][GUEST_TLB_ENTRIES][GUEST_TLB_DATA_WAYS]; /* GUEST_TLB_READ, GUEST_TLB_WRITE */
	guest_tlb_entry_t fetch_table[GUEST_TLB_ENTRIES][GUEST_TLB_FETCH_WAYS];
	uint8_t data_rr[2][GUEST_TLB_ENTRIES];                  /* round-robin victim way per data set */
	uint8_t fetch_rr[GUEST_TLB_ENTRIES];                    /* round-robin victim way per fetch set */
	uint8_t data_1way_mode;                                 /* 0 = 4-way default, 1 = 1-way rollback */
	/* Per-kind 16-bit segment occupancy masks (bit s set when an entry with EA[0:3]==s is
	 * installed; cleared only after an exhaustive clear/scan confirms none remain).  False
	 * positives are harmless; false negatives are impossible because install() is the sole writer. */
	uint16_t pte_seg_mask[GUEST_TLB_KIND_COUNT];
	uint16_t bat_seg_mask[GUEST_TLB_KIND_COUNT];
	uint16_t any_seg_mask[GUEST_TLB_KIND_COUNT];
	/* #36 Item 10.2b: two-level per-segment PTE slot occupancy bitmaps so mtsr
	 * guest_tlb_flush_segment() is O(populated PTE slots in segment) instead of scanning
	 * 4096 READ + 4096 WRITE + 16384 FETCH slots (~288 KiB). */
	uint64_t pte_word_mask[GUEST_TLB_KIND_COUNT][16];
	uint64_t pte_slot_bmp[GUEST_TLB_KIND_COUNT][16][GUEST_TLB_ENTRIES / 64u];
	guest_tlb_aperture_t apertures[GUEST_TLB_MAX_APERTURES];
	uint32_t aperture_count;
	/* #3493: 256-bit pre-filter (1 bit per 16 MiB chunk, ea >> 24) for eager apertures only.
	 * Zero-initialized guest_tlb_t has all bits clear, keeping zero-init callers safe. */
	uint64_t eager_chunk_bitmap[4];
	guest_tlb_stats_t stats;
} guest_tlb_t;

/* #3493: O(1) 16 MiB-chunk pre-filter for eager apertures. False guarantees no eager
 * aperture overlaps `ea`; true requires an exact range check in guest_tlb_find_aperture(). */
static inline bool guest_tlb_maybe_eager_aperture(const guest_tlb_t *tlb, uint32_t ea)
{
	return tlb && ((tlb->eager_chunk_bitmap[ea >> 30] &
	                (UINT64_C(1) << ((ea >> 24) & 63u))) != 0);
}

void guest_tlb_init(guest_tlb_t *tlb);
/* Configure READ/WRITE data-TLB rollback mode (one_way=true restricts install/lookup to way 0). */
void guest_tlb_set_data_1way(guest_tlb_t *tlb, bool one_way);

/* Returns the aperture index, or -1 if full, overlapping an existing aperture, empty, or
 * wrapping past 2^32.  Overlap is refused so one EA can never belong to two owners. */
int guest_tlb_add_aperture(guest_tlb_t *tlb, const char *name, uint32_t base, uint32_t size);

/* Register a miss-only fallback aperture: translated through BAT/HTAB whenever mapped, and
 * served flat only on TRANSLATION_MISS when `admit(opaque, ea)` returns true (NULL = always
 * admit on miss). */
int guest_tlb_add_fallback_aperture(guest_tlb_t *tlb, const char *name, uint32_t base,
                                    uint32_t size, guest_tlb_aperture_fallback_fn admit,
                                    void *opaque);

/* Index of the eager (pre-walk) aperture containing `ea`, or -1.  Fallback-on-miss
 * apertures never match here so guest maps, real mode, and TLB hits take precedence. */
int guest_tlb_find_aperture(const guest_tlb_t *tlb, uint32_t ea);

/* True when `ea` lies in a fallback aperture whose predicate currently admits it. */
bool guest_tlb_fallback_admitted(const guest_tlb_t *tlb, uint32_t ea);

/* Fast path.  True on a hit with *out_pa = pa_page | (ea & 0xfff).  Never walks, never
 * changes R/C.  The caller handles real mode (MSR[DR]/[IR] = 0) before calling: a real-
 * mode access must not consult or populate the TLB. */
bool guest_tlb_lookup(guest_tlb_t *tlb, guest_tlb_kind_t kind, uint32_t ea, bool problem_state,
                      uint32_t *out_pa);

/* Atomically replace the big-endian PTE word at guest physical `pa` if it still equals
 * `expected`.  Returns true when the word was replaced.  False with *out_current set means
 * the word changed underneath; false with the read failing means a backend failure. */
typedef bool (*guest_tlb_cas_be32_fn)(void *opaque, uint32_t pa, uint32_t expected,
                                      uint32_t desired, uint32_t *out_current);

typedef enum guest_tlb_fill_status {
	GUEST_TLB_FILL_INVALID_ARGUMENT = 0,
	GUEST_TLB_FILL_REAL,          /* translation off: identity, nothing cached */
	GUEST_TLB_FILL_OK,            /* entry installed; *out_pa valid */
	GUEST_TLB_FILL_FAULT,         /* deliver DSI/ISI with out->fault_bits */
	GUEST_TLB_FILL_DIRECT_STORE,  /* SR[T]=1: a fault class the caller must classify */
	GUEST_TLB_FILL_APERTURE,      /* EA is emulator-invented: serve on host backing */
	GUEST_TLB_FILL_BACKEND_FAILURE
} guest_tlb_fill_status_t;

typedef struct guest_tlb_fill_result {
	guest_tlb_fill_status_t status;
	uint32_t pa;
	/* For FAULT: DSISR (data) or SRR1 bits 1-4 (fetch).  Data: 0x40000000 no translation,
	 * 0x08000000 protection, | 0x02000000 on a store.  Fetch: 0x40000000 no translation,
	 * 0x10000000 no-execute or guarded, 0x08000000 protection. */
	uint32_t fault_bits;
	int aperture;                 /* for APERTURE: its index, else -1 */
	uint8_t route;
	bool rc_written;              /* this fill changed the PTE's R or C bit */
} guest_tlb_fill_result_t;

/* Slow path: walk the live map, set R (and C on a write) through `cas`, and install the
 * entry.  A write fill also installs the read entry, because a page whose C is set is
 * readable.  A read fill never installs a write entry: the first store to a clean page
 * must miss once to set C (design §4.1). */
guest_tlb_fill_status_t guest_tlb_fill(guest_tlb_t *tlb, guest_tlb_kind_t kind,
                                       const paged_mmu_arch_state_t *state, uint32_t ea,
                                       paged_mmu_read_be32_fn read_be32,
                                       guest_tlb_cas_be32_fn cas, void *opaque,
                                       guest_tlb_fill_result_t *out);

/* tlbie: invalidate every entry whose page index EA[4:19] matches, in every table. */
void guest_tlb_invalidate_page(guest_tlb_t *tlb, uint32_t ea);

/* Drop one cached entry for `ea` (unhosted/unreadable frame cleanup, without counting a
 * guest invalidation).  For GUEST_TLB_FETCH, bumps g_guest_tlb_fetch_epoch. */
void guest_tlb_forget(guest_tlb_t *tlb, guest_tlb_kind_t kind, uint32_t ea);

/* tlbia, mtsdr1, and any host write to the HTAB or host BAT. */
void guest_tlb_flush_all(guest_tlb_t *tlb);

/* mtsr/mtsrin: flush only PTE-backed entries in segment sr_idx (0..15). BAT entries take
 * priority over segment registers (paged_mmu.cpp) and are preserved; g_guest_tlb_fetch_epoch
 * is bumped only when at least one GUEST_TLB_FETCH PTE entry in sr_idx was cleared. */
void guest_tlb_flush_segment(guest_tlb_t *tlb, uint32_t sr_idx);

/* mtspr IBAT/DBAT: invalidate only the side (DBAT -> READ/WRITE; IBAT -> FETCH) and only
 * entries whose EA matches either the old or new valid BATU block (exact paged_mmu.cpp
 * BL/BEPI semantics, clearing both BAT and PTE routes since enabling a BAT shadows PTEs
 * and disabling exposes them).  No-op when both old_batu and new_batu have Vs=Vp=0.
 * For IBAT, bumps g_guest_tlb_fetch_epoch iff at least one FETCH entry was cleared;
 * DBAT writes never touch GUEST_TLB_FETCH or g_guest_tlb_fetch_epoch. */
void guest_tlb_flush_bat(guest_tlb_t *tlb, bool is_dbat, uint32_t old_batu, uint32_t new_batu);

/* ---- §2.3: the host HLE resolver ------------------------------------------------------
 * HLE runs inside an EmulOp/native-op handler on behalf of trapped guest code and cannot
 * take a DSI.  Order: TLB, DBAT, PTE (setting R/C), then the NanoKernel page-list frame for
 * a resident page - the frame the NK would install after the DSI.  A page-list frame is
 * NEVER cached: the CPU lanes must still take that DSI themselves.
 *
 * S5 dirty-bit contract (#2871 Stage 4): when an HLE write resolves through the NanoKernel's
 * 68040 FlatPageList (no HTAB PTE matched), guest_tlb_resolve_effective_flat() uses
 * guest_tlb_flat_page_resolve_and_dirty() to atomically set M68pdUsed | M68pdModified (0x18)
 * in the 68040 descriptor (and R | C in the linked HTAB PTE when M68pdInHTAB is set) via
 * `cas`, failing closed if the dirty update cannot be committed.  That guarantees VM Storage
 * page-out (VMIsUnmodified / DeletePTE) and later PutPTE installation never treat an HLE-
 * written page as clean.  The legacy callback-only guest_tlb_resolve_effective() does not
 * mutate the page list on its own (used by DiskPrime's transaction layer, which explicitly
 * refuses PAGE_LIST writes with Refusal::PageListWrite). */

/* 68040 Page Descriptor bits used by Mac OS 9 NanoKernel FlatPageList (Defines.s). */
#define GUEST_TLB_M68PD_RESIDENT       0x00000001u
#define GUEST_TLB_M68PD_WRITE_PROTECT  0x00000004u
#define GUEST_TLB_M68PD_USED           0x00000008u
#define GUEST_TLB_M68PD_MODIFIED       0x00000010u
#define GUEST_TLB_M68PD_IN_HTAB        0x00000800u

typedef enum guest_tlb_page_list_status {
	GUEST_TLB_PAGE_LIST_RESIDENT = 0,
	GUEST_TLB_PAGE_LIST_NONRESIDENT,
	GUEST_TLB_PAGE_LIST_FAILURE
} guest_tlb_page_list_status_t;

/* Return the physical frame (page base) the page list holds for logical page `ea >> 12`,
 * and whether the page is writable (the 68040 descriptor's WP bit clear). */
typedef guest_tlb_page_list_status_t (*guest_tlb_page_list_fn)(void *opaque, uint32_t ea,
                                                               uint32_t *out_frame,
                                                               bool *out_writable);

typedef struct guest_tlb_flat_page_list {
	uint32_t flat_pa;     /* KDP+0x6b0 FlatPageListPtr (guest physical, 4-byte aligned) */
	uint32_t entries;     /* KDP+0x6a8 VMLogicalPages */
	uint32_t htaborg;     /* SDR1 & 0xffff0000 */
	uint32_t htab_bytes;  /* ((SDR1 & 0x1ff) + 1) << 16 */
} guest_tlb_flat_page_list_t;

/* Return the live NanoKernel FlatPageList geometry on demand when an HLE walk misses HTAB.
 * Returning false fails closed (GUEST_TLB_RESOLVE_REFUSED_OTHER). */
typedef bool (*guest_tlb_flat_page_list_info_fn)(void *opaque,
                                                 guest_tlb_flat_page_list_t *out);

typedef enum guest_tlb_resolve_status {
	GUEST_TLB_RESOLVE_INVALID_ARGUMENT = 0,
	GUEST_TLB_RESOLVE_REAL,
	GUEST_TLB_RESOLVE_TLB,
	GUEST_TLB_RESOLVE_MAP,            /* DBAT or PTE, via a fill */
	GUEST_TLB_RESOLVE_PAGE_LIST,
	GUEST_TLB_RESOLVE_APERTURE,
	GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT,
	GUEST_TLB_RESOLVE_REFUSED_PROTECTION,
	GUEST_TLB_RESOLVE_REFUSED_OTHER   /* direct-store, page-list failure, backend failure */
} guest_tlb_resolve_status_t;

guest_tlb_resolve_status_t guest_tlb_resolve_effective(
	guest_tlb_t *tlb, const paged_mmu_arch_state_t *state, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas,
	guest_tlb_page_list_fn page_list, void *opaque, uint32_t *out_pa);

/* Decode a NanoKernel 68040 FlatPageList entry for `ea` and, when `write_access` is true
 * and the page is resident and writable, atomically mark it used+modified via `cas` (both
 * the 68040 descriptor's M68pdUsed|M68pdModified bits and, when M68pdInHTAB is set, the
 * linked HTAB PTE's R|C bits).  Never mutates guest memory on reads or write-protected
 * pages; fails closed (GUEST_TLB_PAGE_LIST_FAILURE) if `cas` fails or retries exhaust. */
guest_tlb_page_list_status_t guest_tlb_flat_page_resolve_and_dirty(
	guest_tlb_t *tlb, const guest_tlb_flat_page_list_t *list, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas, void *opaque,
	uint32_t *out_frame, bool *out_writable);

/* Same effective-map order as guest_tlb_resolve_effective(), but resolves PAGE_LIST misses
 * through guest_tlb_flat_page_resolve_and_dirty() so HLE writes record dirty state before
 * returning a frame. */
guest_tlb_resolve_status_t guest_tlb_resolve_effective_flat(
	guest_tlb_t *tlb, const paged_mmu_arch_state_t *state, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas,
	guest_tlb_flat_page_list_info_fn flat_info, void *opaque, uint32_t *out_pa);

/* #2871 perf2: a process-wide counter bumped by every change that can alter what a FETCH
 * lookup, fill or aperture test returns for some EA: a FETCH-kind install that evicts another
 * valid entry, any page
 * invalidation, any flush, an aperture registration, and any direct clear of a FETCH entry
 * (guest_tlb_note_fetch_change).  A caller that memoises a fetch translation together with
 * the epoch it saw may reuse it while the epoch is unchanged: the table and the aperture
 * list are then exactly what they were.  It does NOT cover the guest editing a PTE without
 * an invalidation -- but neither does the TLB itself, so a memo is never staler than it. */
extern uint64_t g_guest_tlb_fetch_epoch;
static inline void guest_tlb_note_fetch_change(void) { ++g_guest_tlb_fetch_epoch; }

/* ---- #2871 Stage 4: bounded PA-page -> EA-page reverse index for icbi cross-alias -----
 * WHY (technical).  Both the AArch64 JIT (xl_key = pa_page | mode) and decode cache
 * (bi->xl_pa) index cached code by guest EA, while PowerPC icbi invalidates by physical
 * cache line.  Under VM paging:
 *   1. Two logical EAs may map the same physical frame simultaneously (multi-EA alias).
 *   2. A frame PA previously compiled at EA1 may be evicted (tlbie EA1 leaves JIT block
 *      (EA1, PA|1) cached), reused via EA2 or IR=0 PA, overwritten, and icbi'd via EA2/PA;
 *      if EA1 later maps PA again, (EA1, PA|1) would match stale code unless icbi on PA
 *      invalidated EA1.
 * Entries persist across tlbie and guest_tlb_flush_all (neither flushes the JIT) and are
 * removed only when icbi invalidates the full alias page or on a full code-cache flush /
 * boot reset.  When a 4-way bucket overflows, bucket_overflow[b] is latched so any later
 * icbi querying that bucket reports *out_overflow=true and the caller fails safe by
 * flushing both code caches and resetting the index (never silently dropping an alias). */
#define GUEST_TLB_PA_BUCKETS 8192u
#define GUEST_TLB_PA_WAYS    4u

typedef struct guest_tlb_pa_slot {
	uint32_t pa_tag;    /* (pa_page & ~0xfff) | 1u when occupied, 0 when empty */
	uint32_t ea_page;   /* ea_page & ~0xfff */
} guest_tlb_pa_slot_t;

typedef struct guest_tlb_pa_index_stats {
	uint64_t inserts;
	uint64_t dedup_hits;
	uint64_t queries;
	uint64_t alias_hits;
	uint64_t bucket_overflows;
	uint64_t overflow_flushes;
} guest_tlb_pa_index_stats_t;

typedef struct guest_tlb_pa_index {
	guest_tlb_pa_slot_t buckets[GUEST_TLB_PA_BUCKETS][GUEST_TLB_PA_WAYS];
	uint8_t bucket_overflow[GUEST_TLB_PA_BUCKETS];
	guest_tlb_pa_index_stats_t stats;
} guest_tlb_pa_index_t;

void guest_tlb_pa_index_init(guest_tlb_pa_index_t *idx);
/* Clear all recorded entries and overflow flags while preserving cumulative stats; bumps
 * g_guest_tlb_fetch_epoch so fetch memos re-populate the index on subsequent compiles. */
void guest_tlb_pa_index_reset(guest_tlb_pa_index_t *idx);
/* Record that executable code at logical page `ea_page` was fetched from `pa_page`. */
void guest_tlb_pa_index_record(guest_tlb_pa_index_t *idx, uint32_t pa_page, uint32_t ea_page);
/* Collect and remove all recorded EA pages for `pa_page` other than `exclude_ea_page`
 * (kept because a sub-page icbi in interpreter mode may leave other blocks on that page
 * live).  On bucket overflow or output buffer exhaustion, sets *out_overflow = true so the
 * caller performs a full code-cache flush and resets the index.  When any alias is removed,
 * bumps g_guest_tlb_fetch_epoch so a re-compiled alias re-enters the index. */
unsigned guest_tlb_pa_index_take_aliases(guest_tlb_pa_index_t *idx, uint32_t pa_page,
                                         uint32_t exclude_ea_page, uint32_t *out, unsigned cap,
                                         bool *out_overflow);

/* Whole-machine VM snapshot contract: guest_tlb commits every PTE R/C update
 * synchronously via atomic CAS before installing an entry and buffers zero
 * deferred/dirty state.  Flushing on restore guarantees a clean cold rebuild
 * from the restored guest HTAB/BAT/SR while preserving registered host
 * apertures and advancing g_guest_tlb_fetch_epoch. */
bool ss_snapshot_guest_tlb_has_deferred_state(const guest_tlb_t *tlb);
void ss_snapshot_guest_tlb_post_restore_flush(guest_tlb_t *tlb,
                                              guest_tlb_pa_index_t *pa_index);

#ifdef __cplusplus
}
#endif

#endif /* GUEST_TLB_H */
