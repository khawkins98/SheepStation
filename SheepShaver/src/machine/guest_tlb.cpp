/*
 *  guest_tlb.cpp - #1621 S2: the software TLB core as a library (zero boots)
 *
 *  Contract and deliberate limits: guest_tlb.h.  Translation authority is the existing
 *  pure walkers in paged_mmu.cpp; this file only caches their answers, applies the R/C
 *  side effects the walkers deliberately leave to the caller, and maps their statuses to
 *  the DSI/ISI the guest must take.
 */
#include "guest_tlb.h"

#include <string.h>

static_assert(GUEST_TLB_ENTRIES != 0 && (GUEST_TLB_ENTRIES & (GUEST_TLB_ENTRIES - 1u)) == 0 &&
              GUEST_TLB_ENTRIES <= 65536u,
              "tlbie superset argument needs a power-of-two table of at most 2^16 slots");
static_assert(GUEST_TLB_DATA_WAYS != 0 &&
              (GUEST_TLB_DATA_WAYS & (GUEST_TLB_DATA_WAYS - 1u)) == 0,
              "DATA way count must be a power of two");
static_assert(GUEST_TLB_FETCH_WAYS != 0 &&
              (GUEST_TLB_FETCH_WAYS & (GUEST_TLB_FETCH_WAYS - 1u)) == 0,
              "FETCH way count must be a power of two");
static_assert(GUEST_TLB_PA_BUCKETS != 0 &&
              (GUEST_TLB_PA_BUCKETS & (GUEST_TLB_PA_BUCKETS - 1u)) == 0,
              "PA reverse index bucket count must be a power of two");

namespace {

const uint32_t kPageMask = 0xfffff000u;
const uint32_t kTlbiePageMask = 0x0ffff000u; /* EA[4:19]: 16-bit page index across all segments */
const uint32_t kTagValid = 0x1u;
const uint32_t kTagProblem = 0x2u;
const uint32_t kPteReferenced = 0x00000100u;
const uint32_t kPteChanged = 0x00000080u;

/* A lost compare-and-swap means the PTE changed between the walk and the update (another
 * CPU or our own host code rewrote it).  Re-walking is the only correct response, since
 * the new word may name a different frame or deny the access.  The bound keeps a PTE that
 * flips forever from wedging the CPU thread; exhausting it reports a backend failure
 * rather than installing a translation nobody verified. */
const unsigned kRcRetryLimit = 4;

const uint32_t kDsiNoTranslation = 0x40000000u;
const uint32_t kDsiProtection = 0x08000000u;
const uint32_t kDsiStore = 0x02000000u;
const uint32_t kIsiNoTranslation = 0x40000000u;
const uint32_t kIsiNoExecuteOrGuarded = 0x10000000u;
const uint32_t kIsiProtection = 0x08000000u;

inline uint32_t slot_of(uint32_t ea)
{
	return (ea >> 12) & (GUEST_TLB_ENTRIES - 1u);
}

inline uint32_t tag_of(uint32_t ea, bool problem_state)
{
	return (ea & kPageMask) | (problem_state ? kTagProblem : 0u) | kTagValid;
}

inline bool problem_state_of(const paged_mmu_arch_state_t *state)
{
	return (state->msr & 0x4000u) != 0;
}

void install(guest_tlb_t *tlb, guest_tlb_kind_t kind, uint32_t ea, bool problem_state,
             uint32_t pa, uint8_t route)
{
	const uint32_t slot = slot_of(ea);
	const uint32_t tag = tag_of(ea, problem_state);
	const uint32_t seg = ea >> 28;
	const uint16_t seg_bit = (uint16_t)(1u << seg);
	if (kind == GUEST_TLB_FETCH) {
		guest_tlb_entry_t *ways = tlb->fetch_table[slot];
		unsigned target = GUEST_TLB_FETCH_WAYS;
		for (unsigned w = 0; w < GUEST_TLB_FETCH_WAYS; ++w) {
			if (ways[w].tag == tag) {
				target = w;
				break;
			}
			if (ways[w].tag == 0 && target == GUEST_TLB_FETCH_WAYS)
				target = w;
		}
		if (target == GUEST_TLB_FETCH_WAYS) {
			/* #2871 perf2 fetch epoch: only an install that EVICTS another valid page's
			 * fetch entry can leave a memoised page absent from GUEST_TLB_FETCH.  With
			 * 4-way associativity, routine arena/app/PR collisions coexist without
			 * bumping the epoch. */
			target = tlb->fetch_rr[slot] & (GUEST_TLB_FETCH_WAYS - 1u);
			tlb->fetch_rr[slot] = (uint8_t)((target + 1u) & (GUEST_TLB_FETCH_WAYS - 1u));
			tlb->stats.fetch_evicts++;
			guest_tlb_note_fetch_change();
		}
		ways[target].tag = tag;
		ways[target].pa_page = pa & kPageMask;
		ways[target].route = route;
	} else {
		guest_tlb_entry_t *ways = tlb->table[kind][slot];
		const unsigned nways = tlb->data_1way_mode ? 1u : GUEST_TLB_DATA_WAYS;
		unsigned target = nways;
		for (unsigned w = 0; w < nways; ++w) {
			if (ways[w].tag == tag) {
				target = w;
				break;
			}
			if (ways[w].tag == 0 && target == nways)
				target = w;
		}
		if (target == nways) {
			if (nways == 1u) {
				target = 0u;
			} else {
				target = tlb->data_rr[kind][slot] & (GUEST_TLB_DATA_WAYS - 1u);
				tlb->data_rr[kind][slot] = (uint8_t)((target + 1u) & (GUEST_TLB_DATA_WAYS - 1u));
			}
			tlb->stats.data_evicts[kind]++;
		}
		ways[target].tag = tag;
		ways[target].pa_page = pa & kPageMask;
		ways[target].route = route;
	}
	tlb->any_seg_mask[kind] |= seg_bit;
	if (route == GUEST_TLB_ROUTE_PTE) {
		const uint32_t word = slot >> 6;
		tlb->pte_seg_mask[kind] |= seg_bit;
		tlb->pte_slot_bmp[kind][seg][word] |= UINT64_C(1) << (slot & 63u);
		tlb->pte_word_mask[kind][seg] |= UINT64_C(1) << word;
	} else {
		tlb->bat_seg_mask[kind] |= seg_bit;
	}
}

void clear_data_bat_one(guest_tlb_t *tlb, uint32_t batu)
{
	if ((batu & 3u) == 0)
		return;
	const uint32_t seg = batu >> 28;
	const uint16_t seg_bit = (uint16_t)(1u << seg);
	const uint32_t bl = (batu >> 2) & 0x7ffu;
	const uint32_t hmask = (bl << 17) | 0x1ffffu;
	const uint32_t bepi = (batu & 0xfffe0000u) & ~hmask;
	const bool contiguous = (bl & (bl + 1u)) == 0;
	const uint32_t pages = (bl + 1u) * 32u;
	for (unsigned k = 0; k < 2u; ++k) {
		if ((tlb->any_seg_mask[k] & seg_bit) == 0)
			continue;
		if (contiguous && pages < GUEST_TLB_ENTRIES) {
			const uint32_t start = (bepi >> 12) & (GUEST_TLB_ENTRIES - 1u);
			for (uint32_t p = 0; p < pages; ++p) {
				const uint32_t slot = (start + p) & (GUEST_TLB_ENTRIES - 1u);
				guest_tlb_entry_t *ways = tlb->table[k][slot];
				for (unsigned w = 0; w < GUEST_TLB_DATA_WAYS; ++w) {
					if (ways[w].tag != 0 && (ways[w].tag & ~hmask) == bepi)
						ways[w].tag = 0;
				}
			}
		} else {
			bool any_left = false, pte_left = false, bat_left = false;
			for (uint32_t i = 0; i < GUEST_TLB_ENTRIES; ++i) {
				guest_tlb_entry_t *ways = tlb->table[k][i];
				for (unsigned w = 0; w < GUEST_TLB_DATA_WAYS; ++w) {
					const uint32_t tag = ways[w].tag;
					if (tag == 0)
						continue;
					if ((tag & ~hmask) == bepi) {
						ways[w].tag = 0;
					} else if ((tag >> 28) == seg) {
						any_left = true;
						if (ways[w].route == GUEST_TLB_ROUTE_PTE)
							pte_left = true;
						else
							bat_left = true;
					}
				}
			}
			if (!any_left)
				tlb->any_seg_mask[k] &= (uint16_t)~seg_bit;
			if (!bat_left)
				tlb->bat_seg_mask[k] &= (uint16_t)~seg_bit;
			if (!pte_left) {
				tlb->pte_seg_mask[k] &= (uint16_t)~seg_bit;
				uint64_t wm = tlb->pte_word_mask[k][seg];
				tlb->pte_word_mask[k][seg] = 0;
				while (wm != 0) {
					const unsigned w = (unsigned)__builtin_ctzll(wm);
					wm &= wm - 1u;
					tlb->pte_slot_bmp[k][seg][w] = 0;
				}
			}
		}
	}
}

bool clear_fetch_bat_one(guest_tlb_t *tlb, uint32_t batu)
{
	if ((batu & 3u) == 0)
		return false;
	const uint32_t seg = batu >> 28;
	const uint16_t seg_bit = (uint16_t)(1u << seg);
	if ((tlb->any_seg_mask[GUEST_TLB_FETCH] & seg_bit) == 0)
		return false;
	const uint32_t bl = (batu >> 2) & 0x7ffu;
	const uint32_t hmask = (bl << 17) | 0x1ffffu;
	const uint32_t bepi = (batu & 0xfffe0000u) & ~hmask;
	const bool contiguous = (bl & (bl + 1u)) == 0;
	const uint32_t pages = (bl + 1u) * 32u;
	bool had_fetch = false;
	if (contiguous && pages < GUEST_TLB_ENTRIES) {
		const uint32_t start = (bepi >> 12) & (GUEST_TLB_ENTRIES - 1u);
		for (uint32_t p = 0; p < pages; ++p) {
			const uint32_t slot = (start + p) & (GUEST_TLB_ENTRIES - 1u);
			guest_tlb_entry_t *ways = tlb->fetch_table[slot];
			for (unsigned w = 0; w < GUEST_TLB_FETCH_WAYS; ++w) {
				if (ways[w].tag != 0 && (ways[w].tag & ~hmask) == bepi) {
					ways[w].tag = 0;
					had_fetch = true;
				}
			}
		}
		return had_fetch;
	}
	bool any_left = false, pte_left = false, bat_left = false;
	for (uint32_t i = 0; i < GUEST_TLB_ENTRIES; ++i) {
		guest_tlb_entry_t *ways = tlb->fetch_table[i];
		for (unsigned w = 0; w < GUEST_TLB_FETCH_WAYS; ++w) {
			const uint32_t tag = ways[w].tag;
			if (tag == 0)
				continue;
			if ((tag & ~hmask) == bepi) {
				ways[w].tag = 0;
				had_fetch = true;
			} else if ((tag >> 28) == seg) {
				any_left = true;
				if (ways[w].route == GUEST_TLB_ROUTE_PTE)
					pte_left = true;
				else
					bat_left = true;
			}
		}
	}
	if (!any_left)
		tlb->any_seg_mask[GUEST_TLB_FETCH] &= (uint16_t)~seg_bit;
	if (!bat_left)
		tlb->bat_seg_mask[GUEST_TLB_FETCH] &= (uint16_t)~seg_bit;
	if (!pte_left) {
		tlb->pte_seg_mask[GUEST_TLB_FETCH] &= (uint16_t)~seg_bit;
		uint64_t wm = tlb->pte_word_mask[GUEST_TLB_FETCH][seg];
		tlb->pte_word_mask[GUEST_TLB_FETCH][seg] = 0;
		while (wm != 0) {
			const unsigned w = (unsigned)__builtin_ctzll(wm);
			wm &= wm - 1u;
			tlb->pte_slot_bmp[GUEST_TLB_FETCH][seg][w] = 0;
		}
	}
	return had_fetch;
}

void result_init(guest_tlb_fill_result_t *out)
{
	memset(out, 0, sizeof(*out));
	out->status = GUEST_TLB_FILL_INVALID_ARGUMENT;
	out->aperture = -1;
}

/* Set the R bit (and C for a store) in pte1 if they are not already set.  Returns false
 * when the CAS lost or the backend failed; *lost distinguishes the two. */
bool update_rc(guest_tlb_t *tlb, guest_tlb_cas_be32_fn cas, void *opaque,
               uint32_t pte1_address, uint32_t pte1, bool store, bool *lost, bool *written)
{
	*lost = false;
	*written = false;
	const uint32_t want = kPteReferenced | (store ? kPteChanged : 0u);
	if ((pte1 & want) == want)
		return true;
	if (!cas)
		return false;
	/* Preloaded so a backend that fails without reporting the word reads as a failure,
	 * not as a lost race to retry. */
	uint32_t current = pte1;
	if (cas(opaque, pte1_address, pte1, pte1 | want, &current)) {
		tlb->stats.rc_updates++;
		*written = true;
		return true;
	}
	if (current != pte1) {
		tlb->stats.rc_retries++;
		*lost = true;
	}
	return false;
}

guest_tlb_fill_status_t fill_data(guest_tlb_t *tlb, guest_tlb_kind_t kind,
                                  const paged_mmu_arch_state_t *state, uint32_t ea,
                                  paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas,
                                  void *opaque, guest_tlb_fill_result_t *out)
{
	const bool store = kind == GUEST_TLB_WRITE;
	const bool problem = problem_state_of(state);
	for (unsigned attempt = 0; attempt <= kRcRetryLimit; ++attempt) {
		paged_mmu_data_walk_t walk;
		paged_mmu_walk_data(state, ea, store, read_be32, opaque, &walk);
		switch (walk.status) {
		case PAGED_MMU_DATA_RESOLVED_REAL:
			out->pa = ea;
			return out->status = GUEST_TLB_FILL_REAL;
		case PAGED_MMU_DATA_RESOLVED_BAT:
			/* BATs have no R/C.  A write-permitted BAT is also readable (data_bat_permission:
			 * PP=01 read-only, PP=1x read/write), so a write fill can seed the read table. */
			install(tlb, kind, ea, problem, walk.pa, GUEST_TLB_ROUTE_BAT);
			if (store)
				install(tlb, GUEST_TLB_READ, ea, problem, walk.pa, GUEST_TLB_ROUTE_BAT);
			out->pa = walk.pa;
			out->route = GUEST_TLB_ROUTE_BAT;
			tlb->stats.fills[kind]++;
			return out->status = GUEST_TLB_FILL_OK;
		case PAGED_MMU_DATA_RESOLVED_PTE: {
			bool lost = false, written = false;
			if (!update_rc(tlb, cas, opaque, walk.pte1_address, walk.pte1, store, &lost,
			               &written)) {
				if (lost)
					continue;
				return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
			}
			install(tlb, kind, ea, problem, walk.pa, GUEST_TLB_ROUTE_PTE);
			/* C is now set, so the page is readable through the same PTE (PP permits a store
			 * only where it permits a load). */
			if (store)
				install(tlb, GUEST_TLB_READ, ea, problem, walk.pa, GUEST_TLB_ROUTE_PTE);
			out->pa = walk.pa;
			out->route = GUEST_TLB_ROUTE_PTE;
			out->rc_written = written;
			tlb->stats.fills[kind]++;
			return out->status = GUEST_TLB_FILL_OK;
		}
		case PAGED_MMU_DATA_TRANSLATION_MISS:
			out->fault_bits = kDsiNoTranslation | (store ? kDsiStore : 0u);
			tlb->stats.faults[kind]++;
			return out->status = GUEST_TLB_FILL_FAULT;
		case PAGED_MMU_DATA_PROTECTION:
			/* MPC7400UM Table 5-8: a matched-PTE protection violation sets R (not C) before
			 * the DSI.  guest_data_mmu.cpp complete_pte_protection_fault does the same; a
			 * different R here would make the NK's page aging depend on which lane ran
			 * (design §3.1).  A BAT-owned fault has no PTE and updates nothing. */
			if (walk.pte_slot != 0xffu) {
				bool lost = false, written = false;
				if (!update_rc(tlb, cas, opaque, walk.pte1_address, walk.pte1, false, &lost,
				               &written)) {
					if (lost)
						continue;
					return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
				}
				out->rc_written = written;
			}
			out->fault_bits = kDsiProtection | (store ? kDsiStore : 0u);
			tlb->stats.faults[kind]++;
			return out->status = GUEST_TLB_FILL_FAULT;
		case PAGED_MMU_DATA_DIRECT_STORE:
			return out->status = GUEST_TLB_FILL_DIRECT_STORE;
		case PAGED_MMU_DATA_BACKEND_FAILURE:
			return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
		case PAGED_MMU_DATA_INVALID_ARGUMENT:
		default:
			return out->status = GUEST_TLB_FILL_INVALID_ARGUMENT;
		}
	}
	return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
}

guest_tlb_fill_status_t fill_fetch(guest_tlb_t *tlb, const paged_mmu_arch_state_t *state,
                                   uint32_t ea, paged_mmu_read_be32_fn read_be32,
                                   guest_tlb_cas_be32_fn cas, void *opaque,
                                   guest_tlb_fill_result_t *out)
{
	const bool problem = problem_state_of(state);
	for (unsigned attempt = 0; attempt <= kRcRetryLimit; ++attempt) {
		paged_mmu_instruction_walk_t walk;
		paged_mmu_walk_instruction(state, ea, read_be32, opaque, &walk);
		switch (walk.status) {
		case PAGED_MMU_INSTRUCTION_RESOLVED_REAL:
			out->pa = ea;
			return out->status = GUEST_TLB_FILL_REAL;
		case PAGED_MMU_INSTRUCTION_RESOLVED_BAT:
			install(tlb, GUEST_TLB_FETCH, ea, problem, walk.pa, GUEST_TLB_ROUTE_BAT);
			out->pa = walk.pa;
			out->route = GUEST_TLB_ROUTE_BAT;
			tlb->stats.fills[GUEST_TLB_FETCH]++;
			return out->status = GUEST_TLB_FILL_OK;
		case PAGED_MMU_INSTRUCTION_RESOLVED_PTE: {
			bool lost = false, written = false;
			if (!update_rc(tlb, cas, opaque, walk.pte1_address, walk.pte1, false, &lost,
			               &written)) {
				if (lost)
					continue;
				return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
			}
			install(tlb, GUEST_TLB_FETCH, ea, problem, walk.pa, GUEST_TLB_ROUTE_PTE);
			out->pa = walk.pa;
			out->route = GUEST_TLB_ROUTE_PTE;
			out->rc_written = written;
			tlb->stats.fills[GUEST_TLB_FETCH]++;
			return out->status = GUEST_TLB_FILL_OK;
		}
		case PAGED_MMU_INSTRUCTION_TRANSLATION_MISS:
			out->fault_bits = kIsiNoTranslation;
			tlb->stats.faults[GUEST_TLB_FETCH]++;
			return out->status = GUEST_TLB_FILL_FAULT;
		case PAGED_MMU_INSTRUCTION_PROTECTION:
		case PAGED_MMU_INSTRUCTION_GUARDED:
			/* MPC7400UM Table 5-8: a selected PTE sets R before a protection ISI or the
			 * Guarded rejection, as guest_instruction_mmu.cpp does.  BAT-owned: no update. */
			if (walk.pte_slot != 0xffu) {
				bool lost = false, written = false;
				if (!update_rc(tlb, cas, opaque, walk.pte1_address, walk.pte1, false, &lost,
				               &written)) {
					if (lost)
						continue;
					return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
				}
				out->rc_written = written;
			}
			/* The walker reports PROTECTION before GUARDED; keep both SRR1 reasons. */
			out->fault_bits = walk.status == PAGED_MMU_INSTRUCTION_PROTECTION
				? kIsiProtection | (walk.guarded ? kIsiNoExecuteOrGuarded : 0u)
				: kIsiNoExecuteOrGuarded;
			tlb->stats.faults[GUEST_TLB_FETCH]++;
			return out->status = GUEST_TLB_FILL_FAULT;
		case PAGED_MMU_INSTRUCTION_NO_EXECUTE:
		case PAGED_MMU_INSTRUCTION_DIRECT_STORE:
			/* A fetch from an N=1 or T=1 segment is an ISI with SRR1[3] (PEM ISI); unlike
			 * the data side there is no implementation-specific direct-store bus cycle. */
			out->fault_bits = kIsiNoExecuteOrGuarded;
			tlb->stats.faults[GUEST_TLB_FETCH]++;
			return out->status = GUEST_TLB_FILL_FAULT;
		case PAGED_MMU_INSTRUCTION_BACKEND_FAILURE:
			return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
		case PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT:
		default:
			return out->status = GUEST_TLB_FILL_INVALID_ARGUMENT;
		}
	}
	return out->status = GUEST_TLB_FILL_BACKEND_FAILURE;
}

static bool always_admit_fallback(void *, uint32_t)
{
	return true;
}

static int find_fallback_aperture(const guest_tlb_t *tlb, uint32_t ea)
{
	if (!tlb)
		return -1;
	for (uint32_t i = 0; i < tlb->aperture_count; ++i) {
		const guest_tlb_aperture_t &a = tlb->apertures[i];
		if (a.fallback_admit && (ea - a.base < a.size))
			return (int)i;
	}
	return -1;
}

static int add_aperture_impl(guest_tlb_t *tlb, const char *name, uint32_t base, uint32_t size,
                             guest_tlb_aperture_fallback_fn admit, void *opaque)
{
	if (!tlb || !name || size == 0 || tlb->aperture_count >= GUEST_TLB_MAX_APERTURES)
		return -1;
	/* Entries cache whole 4 KiB pages, so a sub-page aperture would let a fill at a
	 * neighbouring EA cache the page and later translate the aperture's own bytes.
	 * Callers round a smaller region (an XLM block, an MMIO span) out to pages. */
	if ((base | size) & ~kPageMask)
		return -1;
	const uint64_t end = (uint64_t)base + size;
	if (end > UINT64_C(0x100000000))
		return -1;
	for (uint32_t i = 0; i < tlb->aperture_count; ++i) {
		const guest_tlb_aperture_t &a = tlb->apertures[i];
		const uint64_t a_end = (uint64_t)a.base + a.size;
		if ((uint64_t)base < a_end && (uint64_t)a.base < end)
			return -1;
	}
	/* An aperture added after entries were cached could shadow one of them; a stale entry
	 * would keep translating an EA that must now stay on host backing. */
	guest_tlb_flush_all(tlb);
	guest_tlb_aperture_t &a = tlb->apertures[tlb->aperture_count];
	a.name = name;
	a.base = base;
	a.size = size;
	a.hits = 0;
	a.fallback_admit = admit;
	a.fallback_opaque = opaque;
	if (!admit) {
		const uint32_t first_chunk = base >> 24;
		const uint32_t last_chunk = (uint32_t)(end - 1u) >> 24;
		for (uint32_t c = first_chunk; c <= last_chunk; ++c)
			tlb->eager_chunk_bitmap[c >> 6] |= UINT64_C(1) << (c & 63u);
	}
	return (int)tlb->aperture_count++;
}

} // namespace

extern "C" void guest_tlb_init(guest_tlb_t *tlb)
{
	if (tlb)
		memset(tlb, 0, sizeof(*tlb));
	guest_tlb_note_fetch_change();   /* #2871 perf2 fetch epoch: aperture list reset too */
}

extern "C" void guest_tlb_set_data_1way(guest_tlb_t *tlb, bool one_way)
{
	if (!tlb)
		return;
	tlb->data_1way_mode = one_way ? 1u : 0u;
}

extern "C" int guest_tlb_add_aperture(guest_tlb_t *tlb, const char *name, uint32_t base,
                                      uint32_t size)
{
	return add_aperture_impl(tlb, name, base, size, NULL, NULL);
}

extern "C" int guest_tlb_add_fallback_aperture(guest_tlb_t *tlb, const char *name, uint32_t base,
                                               uint32_t size, guest_tlb_aperture_fallback_fn admit,
                                               void *opaque)
{
	return add_aperture_impl(tlb, name, base, size, admit ? admit : always_admit_fallback,
	                         admit ? opaque : NULL);
}

extern "C" int guest_tlb_find_aperture(const guest_tlb_t *tlb, uint32_t ea)
{
	if (!guest_tlb_maybe_eager_aperture(tlb, ea))
		return -1;
	for (uint32_t i = 0; i < tlb->aperture_count; ++i) {
		const guest_tlb_aperture_t &a = tlb->apertures[i];
		if (!a.fallback_admit && (ea - a.base < a.size))
			return (int)i;
	}
	return -1;
}

extern "C" bool guest_tlb_fallback_admitted(const guest_tlb_t *tlb, uint32_t ea)
{
	const int fb = find_fallback_aperture(tlb, ea);
	return fb >= 0 && tlb->apertures[fb].fallback_admit(tlb->apertures[fb].fallback_opaque, ea);
}

extern "C" bool guest_tlb_lookup(guest_tlb_t *tlb, guest_tlb_kind_t kind, uint32_t ea,
                                 bool problem_state, uint32_t *out_pa)
{
	if (!tlb || (unsigned)kind >= GUEST_TLB_KIND_COUNT || !out_pa)
		return false;
	const uint32_t want = tag_of(ea, problem_state);
	if (kind == GUEST_TLB_FETCH) {
		const guest_tlb_entry_t *ways = tlb->fetch_table[slot_of(ea)];
		for (unsigned w = 0; w < GUEST_TLB_FETCH_WAYS; ++w) {
			if (ways[w].tag == want) {
				tlb->stats.hits[GUEST_TLB_FETCH]++;
				*out_pa = ways[w].pa_page | (ea & ~kPageMask);
				return true;
			}
		}
		tlb->stats.misses[GUEST_TLB_FETCH]++;
		return false;
	}
	const guest_tlb_entry_t *ways = tlb->table[kind][slot_of(ea)];
	const unsigned nways = tlb->data_1way_mode ? 1u : GUEST_TLB_DATA_WAYS;
	for (unsigned w = 0; w < nways; ++w) {
		if (ways[w].tag == want) {
			tlb->stats.hits[kind]++;
			*out_pa = ways[w].pa_page | (ea & ~kPageMask);
			return true;
		}
	}
	tlb->stats.misses[kind]++;
	return false;
}

extern "C" guest_tlb_fill_status_t guest_tlb_fill(
	guest_tlb_t *tlb, guest_tlb_kind_t kind, const paged_mmu_arch_state_t *state, uint32_t ea,
	paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas, void *opaque,
	guest_tlb_fill_result_t *out)
{
	if (!out)
		return GUEST_TLB_FILL_INVALID_ARGUMENT;
	result_init(out);
	if (!tlb || !state || (unsigned)kind >= GUEST_TLB_KIND_COUNT)
		return out->status;
	/* Real mode first: an aperture names a translated EA, and DR/IR=0 never translates. */
	const uint32_t enable = kind == GUEST_TLB_FETCH ? 0x20u : 0x10u;
	if ((state->msr & enable) == 0) {
		out->pa = ea;
		return out->status = GUEST_TLB_FILL_REAL;
	}
	const int ap = guest_tlb_find_aperture(tlb, ea);
	if (ap >= 0) {
		tlb->apertures[ap].hits++;
		tlb->stats.aperture_refusals++;
		out->aperture = ap;
		return out->status = GUEST_TLB_FILL_APERTURE;
	}
	const guest_tlb_fill_status_t st = kind == GUEST_TLB_FETCH
		? fill_fetch(tlb, state, ea, read_be32, cas, opaque, out)
		: fill_data(tlb, kind, state, ea, read_be32, cas, opaque, out);
	if (st == GUEST_TLB_FILL_FAULT && (out->fault_bits & 0x40000000u) != 0) {
		const int fb = find_fallback_aperture(tlb, ea);
		if (fb >= 0 && tlb->apertures[fb].fallback_admit(tlb->apertures[fb].fallback_opaque, ea)) {
			tlb->stats.faults[kind]--;
			tlb->apertures[fb].hits++;
			tlb->stats.aperture_refusals++;
			out->fault_bits = 0;
			out->aperture = fb;
			return out->status = GUEST_TLB_FILL_APERTURE;
		}
	}
	return st;
}

/* #2871 perf2 fetch epoch (guest_tlb.h).  aperture registration bumps it through its flush. */
extern "C" { uint64_t g_guest_tlb_fetch_epoch = 1; }

extern "C" void guest_tlb_invalidate_page(guest_tlb_t *tlb, uint32_t ea)
{
	if (!tlb)
		return;
	const uint32_t slot = slot_of(ea);
	const uint32_t page_idx = ea & kTlbiePageMask;
	/* Architectural tlbie matches EA[4:19] (16-bit page index) across all 16 segments and
	 * both MSR[PR] states.  Because slot_of(ea) is a 12-bit suffix of EA[4:19], every entry
	 * matching EA[4:19] resides in this single set; checking page_idx avoids needlessly
	 * evicting unrelated pages 16 MiB away that share the low 12 bits.  #3493: bump
	 * g_guest_tlb_fetch_epoch only when at least one FETCH entry in this set was cleared. */
	for (unsigned k = 0; k < 2u; ++k) {
		guest_tlb_entry_t *ways = tlb->table[k][slot];
		for (unsigned w = 0; w < GUEST_TLB_DATA_WAYS; ++w) {
			if (ways[w].tag != 0 && (ways[w].tag & kTlbiePageMask) == page_idx)
				ways[w].tag = 0;
		}
	}
	bool had_fetch = false;
	guest_tlb_entry_t *ways = tlb->fetch_table[slot];
	for (unsigned w = 0; w < GUEST_TLB_FETCH_WAYS; ++w) {
		if (ways[w].tag != 0 && (ways[w].tag & kTlbiePageMask) == page_idx) {
			ways[w].tag = 0;
			had_fetch = true;
		}
	}
	if (had_fetch)
		guest_tlb_note_fetch_change();
	tlb->stats.page_invalidations++;
}

extern "C" void guest_tlb_forget(guest_tlb_t *tlb, guest_tlb_kind_t kind, uint32_t ea)
{
	if (!tlb || (unsigned)kind >= GUEST_TLB_KIND_COUNT)
		return;
	const uint32_t slot = slot_of(ea);
	if (kind == GUEST_TLB_FETCH) {
		const uint32_t page = ea & kPageMask;
		guest_tlb_entry_t *ways = tlb->fetch_table[slot];
		for (unsigned w = 0; w < GUEST_TLB_FETCH_WAYS; ++w) {
			if (ways[w].tag != 0 && (ways[w].tag & kPageMask) == page)
				ways[w].tag = 0;
		}
		guest_tlb_note_fetch_change();
		return;
	}
	const uint32_t page = ea & kPageMask;
	guest_tlb_entry_t *ways = tlb->table[kind][slot];
	for (unsigned w = 0; w < GUEST_TLB_DATA_WAYS; ++w) {
		if (ways[w].tag != 0 && (ways[w].tag & kPageMask) == page)
			ways[w].tag = 0;
	}
}

extern "C" void guest_tlb_flush_all(guest_tlb_t *tlb)
{
	if (!tlb)
		return;
	memset(tlb->table, 0, sizeof(tlb->table));
	memset(tlb->fetch_table, 0, sizeof(tlb->fetch_table));
	memset(tlb->data_rr, 0, sizeof(tlb->data_rr));
	memset(tlb->fetch_rr, 0, sizeof(tlb->fetch_rr));
	memset(tlb->pte_seg_mask, 0, sizeof(tlb->pte_seg_mask));
	memset(tlb->bat_seg_mask, 0, sizeof(tlb->bat_seg_mask));
	memset(tlb->any_seg_mask, 0, sizeof(tlb->any_seg_mask));
	for (unsigned k = 0; k < GUEST_TLB_KIND_COUNT; ++k) {
		for (unsigned s = 0; s < 16u; ++s) {
			uint64_t wm = tlb->pte_word_mask[k][s];
			tlb->pte_word_mask[k][s] = 0;
			while (wm != 0) {
				const unsigned w = (unsigned)__builtin_ctzll(wm);
				wm &= wm - 1u;
				tlb->pte_slot_bmp[k][s][w] = 0;
			}
		}
	}
	guest_tlb_note_fetch_change();
	tlb->stats.flushes++;
}

extern "C" void guest_tlb_flush_segment(guest_tlb_t *tlb, uint32_t sr_idx)
{
	if (!tlb || sr_idx >= 16u)
		return;
	/* #3493 + #36 Item 10.2b: mtsr/mtsrin modifies SR[sr_idx] only.  In paged_mmu_walk_data()
	 * and paged_mmu_walk_instruction(), privilege-valid DBAT/IBAT matches take priority over
	 * segment registers, so GUEST_TLB_ROUTE_BAT entries are unaffected and preserved.
	 * Only PTE-backed entries whose EA[0:3] == sr_idx depend on SR[sr_idx].  Two-level
	 * per-segment PTE occupancy bitmaps visit only populated slots in sr_idx (O(populated)). */
	const uint32_t seg = sr_idx & 0xfu;
	const uint16_t seg_bit = (uint16_t)(1u << seg);
	bool had_fetch = false;
	for (unsigned k = 0; k < 2u; ++k) {
		if ((tlb->pte_seg_mask[k] & seg_bit) == 0)
			continue;
		uint64_t wm = tlb->pte_word_mask[k][seg];
		tlb->pte_word_mask[k][seg] = 0;
		while (wm != 0) {
			const unsigned w = (unsigned)__builtin_ctzll(wm);
			wm &= wm - 1u;
			uint64_t bits = tlb->pte_slot_bmp[k][seg][w];
			tlb->pte_slot_bmp[k][seg][w] = 0;
			while (bits != 0) {
				const unsigned b = (unsigned)__builtin_ctzll(bits);
				bits &= bits - 1u;
				guest_tlb_entry_t *ways = tlb->table[k][(w << 6) | b];
				for (unsigned way = 0; way < GUEST_TLB_DATA_WAYS; ++way) {
					if (ways[way].tag != 0 && (ways[way].tag >> 28) == seg &&
					    ways[way].route == GUEST_TLB_ROUTE_PTE)
						ways[way].tag = 0;
				}
			}
		}
		tlb->pte_seg_mask[k] &= (uint16_t)~seg_bit;
		if ((tlb->bat_seg_mask[k] & seg_bit) == 0)
			tlb->any_seg_mask[k] &= (uint16_t)~seg_bit;
	}
	if ((tlb->pte_seg_mask[GUEST_TLB_FETCH] & seg_bit) != 0) {
		uint64_t wm = tlb->pte_word_mask[GUEST_TLB_FETCH][seg];
		tlb->pte_word_mask[GUEST_TLB_FETCH][seg] = 0;
		while (wm != 0) {
			const unsigned w = (unsigned)__builtin_ctzll(wm);
			wm &= wm - 1u;
			uint64_t bits = tlb->pte_slot_bmp[GUEST_TLB_FETCH][seg][w];
			tlb->pte_slot_bmp[GUEST_TLB_FETCH][seg][w] = 0;
			while (bits != 0) {
				const unsigned b = (unsigned)__builtin_ctzll(bits);
				bits &= bits - 1u;
				guest_tlb_entry_t *ways = tlb->fetch_table[(w << 6) | b];
				for (unsigned way = 0; way < GUEST_TLB_FETCH_WAYS; ++way) {
					if (ways[way].tag != 0 && (ways[way].tag >> 28) == seg &&
					    ways[way].route == GUEST_TLB_ROUTE_PTE) {
						ways[way].tag = 0;
						had_fetch = true;
					}
				}
			}
		}
		tlb->pte_seg_mask[GUEST_TLB_FETCH] &= (uint16_t)~seg_bit;
		if ((tlb->bat_seg_mask[GUEST_TLB_FETCH] & seg_bit) == 0)
			tlb->any_seg_mask[GUEST_TLB_FETCH] &= (uint16_t)~seg_bit;
	}
	if (had_fetch)
		guest_tlb_note_fetch_change();
	tlb->stats.flushes++;
}

extern "C" void guest_tlb_flush_bat(guest_tlb_t *tlb, bool is_dbat, uint32_t old_batu,
                                    uint32_t new_batu)
{
	if (!tlb || ((old_batu | new_batu) & 3u) == 0)
		return;
	if (is_dbat) {
		clear_data_bat_one(tlb, old_batu);
		if (new_batu != old_batu)
			clear_data_bat_one(tlb, new_batu);
	} else {
		bool had_fetch = clear_fetch_bat_one(tlb, old_batu);
		if (new_batu != old_batu)
			had_fetch = clear_fetch_bat_one(tlb, new_batu) || had_fetch;
		if (had_fetch)
			guest_tlb_note_fetch_change();
	}
	tlb->stats.flushes++;
}

namespace {

/* Shared prefix for HLE effective resolution: real mode, TLB hit, and BAT/PTE fill.
 * Returns true if resolved (or refused by protection/backend) with *out_status set;
 * returns false only on a no-translation fault that should fall through to the page list. */
bool resolve_effective_prefix(guest_tlb_t *tlb, const paged_mmu_arch_state_t *state,
                              uint32_t ea, bool write_access,
                              paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas,
                              void *opaque, uint32_t *out_pa,
                              guest_tlb_resolve_status_t *out_status)
{
	if (!tlb || !state || !out_pa) {
		*out_status = GUEST_TLB_RESOLVE_INVALID_ARGUMENT;
		return true;
	}
	const guest_tlb_kind_t kind = write_access ? GUEST_TLB_WRITE : GUEST_TLB_READ;
	if ((state->msr & 0x10u) == 0) {
		*out_pa = ea;
		*out_status = GUEST_TLB_RESOLVE_REAL;
		return true;
	}
	/* An aperture EA is never installed, so a hit cannot shadow one. */
	if (guest_tlb_lookup(tlb, kind, ea, problem_state_of(state), out_pa)) {
		if (write_access)
			tlb->stats.hle_tlb_writes++;
		*out_status = GUEST_TLB_RESOLVE_TLB;
		return true;
	}
	guest_tlb_fill_result_t r;
	switch (guest_tlb_fill(tlb, kind, state, ea, read_be32, cas, opaque, &r)) {
	case GUEST_TLB_FILL_OK:
		if (write_access)
			tlb->stats.hle_map_writes++;
		*out_pa = r.pa;
		*out_status = GUEST_TLB_RESOLVE_MAP;
		return true;
	case GUEST_TLB_FILL_REAL:
		*out_pa = r.pa;
		*out_status = GUEST_TLB_RESOLVE_REAL;
		return true;
	case GUEST_TLB_FILL_APERTURE:
		*out_pa = ea;
		*out_status = GUEST_TLB_RESOLVE_APERTURE;
		return true;
	case GUEST_TLB_FILL_FAULT:
		break;
	default:
		tlb->stats.hle_refused++;
		*out_status = GUEST_TLB_RESOLVE_REFUSED_OTHER;
		return true;
	}
	/* A protection fault is the guest's answer, not a missing PTE: the NK would not install
	 * a page-list frame for it either. */
	if (r.fault_bits & kDsiProtection) {
		tlb->stats.hle_refused++;
		*out_status = GUEST_TLB_RESOLVE_REFUSED_PROTECTION;
		return true;
	}
	return false;
}

guest_tlb_resolve_status_t finalize_page_list_result(guest_tlb_t *tlb, uint32_t ea,
                                                     bool write_access,
                                                     guest_tlb_page_list_status_t ps,
                                                     uint32_t frame, bool writable,
                                                     uint32_t *out_pa)
{
	switch (ps) {
	case GUEST_TLB_PAGE_LIST_RESIDENT:
		/* The NK would reinstall this page with the page list's protection, so a write
		 * to a write-protected page is the CPU's protection DSI, not a served write. */
		if (write_access && !writable) {
			tlb->stats.hle_refused++;
			return GUEST_TLB_RESOLVE_REFUSED_PROTECTION;
		}
		/* Deliberately NOT installed: the CPU lanes must still take the DSI so the NK
		 * installs the PTE and sets R/C (design §2.1). */
		*out_pa = (frame & kPageMask) | (ea & ~kPageMask);
		tlb->stats.hle_page_list++;
		if (write_access)
			tlb->stats.hle_page_list_writes++;
		else
			tlb->stats.hle_page_list_reads++;
		return GUEST_TLB_RESOLVE_PAGE_LIST;
	case GUEST_TLB_PAGE_LIST_NONRESIDENT:
		tlb->stats.hle_refused++;
		return GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT;
	case GUEST_TLB_PAGE_LIST_FAILURE:
	default:
		tlb->stats.hle_refused++;
		return GUEST_TLB_RESOLVE_REFUSED_OTHER;
	}
}

inline uint32_t pa_index_bucket(uint32_t pa_page)
{
	const uint32_t pfn = pa_page >> 12;
	return (pfn ^ (pfn >> 13)) & (GUEST_TLB_PA_BUCKETS - 1u);
}

} // namespace

extern "C" guest_tlb_resolve_status_t guest_tlb_resolve_effective(
	guest_tlb_t *tlb, const paged_mmu_arch_state_t *state, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas,
	guest_tlb_page_list_fn page_list, void *opaque, uint32_t *out_pa)
{
	guest_tlb_resolve_status_t status = GUEST_TLB_RESOLVE_INVALID_ARGUMENT;
	if (resolve_effective_prefix(tlb, state, ea, write_access, read_be32, cas, opaque, out_pa,
	                             &status))
		return status;
	if (!page_list) {
		tlb->stats.hle_refused++;
		return GUEST_TLB_RESOLVE_REFUSED_OTHER;
	}
	uint32_t frame = 0;
	bool writable = false;
	const guest_tlb_page_list_status_t ps = page_list(opaque, ea, &frame, &writable);
	return finalize_page_list_result(tlb, ea, write_access, ps, frame, writable, out_pa);
}

extern "C" guest_tlb_page_list_status_t guest_tlb_flat_page_resolve_and_dirty(
	guest_tlb_t *tlb, const guest_tlb_flat_page_list_t *list, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas, void *opaque,
	uint32_t *out_frame, bool *out_writable)
{
	if (!list || !read_be32 || !out_frame || !out_writable)
		return GUEST_TLB_PAGE_LIST_FAILURE;
	*out_frame = 0;
	*out_writable = false;
	if (list->flat_pa == 0 || (list->flat_pa & 3u) != 0 || (ea >> 12) >= list->entries)
		return GUEST_TLB_PAGE_LIST_FAILURE;
	const uint64_t desc_pa64 = (uint64_t)list->flat_pa + (uint64_t)(ea >> 12) * 4u;
	if (desc_pa64 + 4u > UINT64_C(0x100000000))
		return GUEST_TLB_PAGE_LIST_FAILURE;
	const uint32_t desc_pa = (uint32_t)desc_pa64;
	const uint32_t pd_want = GUEST_TLB_M68PD_USED | GUEST_TLB_M68PD_MODIFIED;
	const uint32_t rc_want = kPteReferenced | kPteChanged;

	for (unsigned attempt = 0; attempt <= kRcRetryLimit; ++attempt) {
		uint32_t desc = 0;
		if (!read_be32(opaque, desc_pa, &desc))
			return GUEST_TLB_PAGE_LIST_FAILURE;
		if ((desc & GUEST_TLB_M68PD_RESIDENT) == 0)
			return GUEST_TLB_PAGE_LIST_NONRESIDENT;

		if ((desc & GUEST_TLB_M68PD_IN_HTAB) == 0) {
			/* Direct 68040 page descriptor (no HTAB PTE installed): the descriptor itself
			 * holds the physical frame and the M68pdUsed/M68pdModified bits read by
			 * VMIsUnmodified, VMShouldClean, and PutPTE. */
			const uint32_t frame = desc & kPageMask;
			const bool writable = (desc & GUEST_TLB_M68PD_WRITE_PROTECT) == 0;
			if (!write_access || !writable) {
				*out_frame = frame;
				*out_writable = writable;
				return GUEST_TLB_PAGE_LIST_RESIDENT;
			}
			if ((desc & pd_want) != pd_want) {
				if (!cas)
					return GUEST_TLB_PAGE_LIST_FAILURE;
				uint32_t current = desc;
				if (cas(opaque, desc_pa, desc, desc | pd_want, &current)) {
					if (tlb)
						tlb->stats.hle_page_list_dirty_updates++;
				} else if (current != desc) {
					if (tlb)
						tlb->stats.hle_page_list_dirty_retries++;
					continue;
				} else {
					return GUEST_TLB_PAGE_LIST_FAILURE;
				}
			}
			*out_frame = frame;
			*out_writable = true;
			return GUEST_TLB_PAGE_LIST_RESIDENT;
		}

		/* M68pdInHTAB set: upper 20 bits are a PTE index (8-byte units from HTABORG).
		 * Because VMIsUnmodified and DeletePTE consult the linked PTE's R/C bits while
		 * M68pdInHTAB is set, a write must mark BOTH the linked PTE (R|C) and the 68040
		 * descriptor (M68pdUsed|M68pdModified) atomically, re-walking on any change. */
		const uint64_t off = ((uint64_t)(desc >> 12)) << 3;
		if (list->htab_bytes == 0 || off + 8u > (uint64_t)list->htab_bytes ||
		    (uint64_t)list->htaborg + off + 8u > UINT64_C(0x100000000))
			return GUEST_TLB_PAGE_LIST_FAILURE;
		const uint32_t pte0_pa = list->htaborg + (uint32_t)off;
		const uint32_t pte1_pa = pte0_pa + 4u;
		uint32_t pte0 = 0, pte1 = 0;
		if (!read_be32(opaque, pte0_pa, &pte0) || !read_be32(opaque, pte1_pa, &pte1))
			return GUEST_TLB_PAGE_LIST_FAILURE;
		if ((pte0 & 0x80000000u) == 0)
			return GUEST_TLB_PAGE_LIST_FAILURE;
		const uint32_t frame = pte1 & kPageMask;
		/* PP=11 (3) is unconditionally read-only regardless of segment key. */
		const bool writable = ((desc & GUEST_TLB_M68PD_WRITE_PROTECT) == 0) &&
		                      ((pte1 & 3u) != 3u);
		if (!write_access || !writable) {
			*out_frame = frame;
			*out_writable = writable;
			return GUEST_TLB_PAGE_LIST_RESIDENT;
		}
		if ((pte1 & rc_want) != rc_want) {
			if (!cas)
				return GUEST_TLB_PAGE_LIST_FAILURE;
			uint32_t current = pte1;
			if (cas(opaque, pte1_pa, pte1, pte1 | rc_want, &current)) {
				if (tlb) {
					tlb->stats.rc_updates++;
					tlb->stats.hle_page_list_dirty_inhtab++;
				}
			} else if (current != pte1) {
				if (tlb) {
					tlb->stats.rc_retries++;
					tlb->stats.hle_page_list_dirty_retries++;
				}
				continue;
			} else {
				return GUEST_TLB_PAGE_LIST_FAILURE;
			}
		}
		/* Confirm the linked PTE word0 did not get invalidated or reassigned underneath. */
		uint32_t pte0_check = 0;
		if (!read_be32(opaque, pte0_pa, &pte0_check))
			return GUEST_TLB_PAGE_LIST_FAILURE;
		if (pte0_check != pte0) {
			if (tlb)
				tlb->stats.hle_page_list_dirty_retries++;
			continue;
		}
		if ((desc & pd_want) != pd_want) {
			if (!cas)
				return GUEST_TLB_PAGE_LIST_FAILURE;
			uint32_t current = desc;
			if (cas(opaque, desc_pa, desc, desc | pd_want, &current)) {
				if (tlb)
					tlb->stats.hle_page_list_dirty_updates++;
			} else if (current != desc) {
				if (tlb)
					tlb->stats.hle_page_list_dirty_retries++;
				continue;
			} else {
				return GUEST_TLB_PAGE_LIST_FAILURE;
			}
		} else {
			uint32_t desc_check = 0;
			if (!read_be32(opaque, desc_pa, &desc_check))
				return GUEST_TLB_PAGE_LIST_FAILURE;
			if (desc_check != desc) {
				if (tlb)
					tlb->stats.hle_page_list_dirty_retries++;
				continue;
			}
		}
		*out_frame = frame;
		*out_writable = true;
		return GUEST_TLB_PAGE_LIST_RESIDENT;
	}
	return GUEST_TLB_PAGE_LIST_FAILURE;
}

extern "C" guest_tlb_resolve_status_t guest_tlb_resolve_effective_flat(
	guest_tlb_t *tlb, const paged_mmu_arch_state_t *state, uint32_t ea, bool write_access,
	paged_mmu_read_be32_fn read_be32, guest_tlb_cas_be32_fn cas,
	guest_tlb_flat_page_list_info_fn flat_info, void *opaque, uint32_t *out_pa)
{
	guest_tlb_resolve_status_t status = GUEST_TLB_RESOLVE_INVALID_ARGUMENT;
	if (resolve_effective_prefix(tlb, state, ea, write_access, read_be32, cas, opaque, out_pa,
	                             &status))
		return status;
	guest_tlb_flat_page_list_t list = {};
	if (!flat_info || !flat_info(opaque, &list)) {
		tlb->stats.hle_refused++;
		return GUEST_TLB_RESOLVE_REFUSED_OTHER;
	}
	uint32_t frame = 0;
	bool writable = false;
	const guest_tlb_page_list_status_t ps = guest_tlb_flat_page_resolve_and_dirty(
		tlb, &list, ea, write_access, read_be32, cas, opaque, &frame, &writable);
	return finalize_page_list_result(tlb, ea, write_access, ps, frame, writable, out_pa);
}

extern "C" void guest_tlb_pa_index_init(guest_tlb_pa_index_t *idx)
{
	if (!idx)
		return;
	memset(idx, 0, sizeof(*idx));
}

extern "C" void guest_tlb_pa_index_reset(guest_tlb_pa_index_t *idx)
{
	if (!idx)
		return;
	memset(idx->buckets, 0, sizeof(idx->buckets));
	memset(idx->bucket_overflow, 0, sizeof(idx->bucket_overflow));
	/* Force fetch memos (s_xl_fc) to miss once so re-compiled pages re-enter the index. */
	guest_tlb_note_fetch_change();
}

extern "C" void guest_tlb_pa_index_record(guest_tlb_pa_index_t *idx, uint32_t pa_page,
                                          uint32_t ea_page)
{
	if (!idx)
		return;
	pa_page &= kPageMask;
	ea_page &= kPageMask;
	const uint32_t b = pa_index_bucket(pa_page);
	const uint32_t pa_tag = pa_page | 1u;
	guest_tlb_pa_slot_t *ways = idx->buckets[b];
	int empty = -1;
	for (unsigned w = 0; w < GUEST_TLB_PA_WAYS; ++w) {
		if (ways[w].pa_tag == pa_tag && ways[w].ea_page == ea_page) {
			idx->stats.dedup_hits++;
			return;
		}
		if (ways[w].pa_tag == 0 && empty < 0)
			empty = (int)w;
	}
	if (empty >= 0) {
		ways[empty].pa_tag = pa_tag;
		ways[empty].ea_page = ea_page;
		idx->stats.inserts++;
		return;
	}
	idx->bucket_overflow[b] = 1u;
	idx->stats.bucket_overflows++;
}

extern "C" unsigned guest_tlb_pa_index_take_aliases(guest_tlb_pa_index_t *idx, uint32_t pa_page,
                                                    uint32_t exclude_ea_page, uint32_t *out,
                                                    unsigned cap, bool *out_overflow)
{
	if (out_overflow)
		*out_overflow = false;
	if (!idx)
		return 0;
	idx->stats.queries++;
	pa_page &= kPageMask;
	exclude_ea_page &= kPageMask;
	const uint32_t b = pa_index_bucket(pa_page);
	if (idx->bucket_overflow[b] != 0) {
		idx->stats.overflow_flushes++;
		if (out_overflow)
			*out_overflow = true;
		return 0;
	}
	const uint32_t pa_tag = pa_page | 1u;
	guest_tlb_pa_slot_t *ways = idx->buckets[b];
	unsigned n = 0;
	for (unsigned w = 0; w < GUEST_TLB_PA_WAYS; ++w) {
		if (ways[w].pa_tag != pa_tag)
			continue;
		if (ways[w].ea_page == exclude_ea_page)
			continue;   /* keep: sub-page icbi in interpreter mode may leave other blocks live */
		if (n < cap && out) {
			out[n++] = ways[w].ea_page;
			ways[w].pa_tag = 0;
			ways[w].ea_page = 0;
			idx->stats.alias_hits++;
		} else {
			idx->stats.overflow_flushes++;
			if (out_overflow)
				*out_overflow = true;
			return n;
		}
	}
	if (n > 0)
		guest_tlb_note_fetch_change();
	return n;
}

extern "C" bool ss_snapshot_guest_tlb_has_deferred_state(const guest_tlb_t *tlb)
{
	/* Every PTE R/C mutation in fill_data(), fill_fetch(), and
	 * guest_tlb_flat_page_resolve_and_dirty() is committed synchronously to
	 * guest RAM via cas() before installing or returning a frame.  The TLB
	 * therefore holds zero dirty or deferred bits and is a pure cold-rebuildable
	 * cache over the guest's HTAB/BAT/SR state. */
	(void)tlb;
	return false;
}

extern "C" void ss_snapshot_guest_tlb_post_restore_flush(guest_tlb_t *tlb,
                                                         guest_tlb_pa_index_t *pa_index)
{
	if (tlb)
		guest_tlb_flush_all(tlb);
	if (pa_index)
		guest_tlb_pa_index_init(pa_index);
}
