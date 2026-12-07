/*
 *  fmc_lanes_core.h - #1621 S0: the emulator-independent core of the per-lane
 *  flat-serving census (NS_M18_FLATMAP_CENSUS_LANES).  Header-only so the
 *  offline test (SheepShaver/tools/test_fmc_lanes_core.py) compiles the SAME
 *  code the emulator runs, and mutates it to prove the test can fail.
 *
 *  WHY (technical).  The #1976 EFF census classifies interpreter DR=1 accesses
 *  one at a time, against a verdict cache.  The lanes S0 adds (design
 *  docs/newworld-boot/I1621-TRANSLATION-DESIGN.md §6 S0) cannot all afford a C
 *  call per access: the legacy JIT emits its accesses inline.  So every new
 *  lane instead bumps a per-PAGE counter (one uint32 per 4 KiB guest page, 1 Mi
 *  pages = the whole 32-bit space), and the census classifies each touched page
 *  once per epoch when it DRAINS the counters.  The same arrays feed the
 *  split-view census: for each logical page, which host frame each lane served
 *  it at in the epoch.
 *  WHY (plain).  Counting by page and sorting the pages out every two seconds
 *  costs the hot path one increment, and still gives an exact per-access total.
 *
 *  WHAT THIS DOES NOT ESTABLISH.
 *   - A page's class is decided when its counters drain, so an access is
 *     classified against the map as it stood at the END of its epoch (the
 *     interpreter tally's verdict cache has the same up-to-one-epoch staleness).
 *   - A frame key names host STORAGE (Mach VM object + offset), not guest
 *     intent; two lanes on one key agree on storage, which is all a split means.
 *   - The per-page counters are uint32; an epoch that bumps one page 2^32
 *     times would wrap.  The drain reconciles against a separate 64-bit total
 *     per array, so a wrap shows up as a MISMATCH instead of a quiet undercount.
 */
#ifndef NS_FMC_LANES_CORE_H
#define NS_FMC_LANES_CORE_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

namespace fmc {

enum { PAGES = 1u << 20 };          /* 4 GiB / 4 KiB: every 32-bit guest page */

/* The emitted JIT lanes' ids, shared by the emitter (ppc-jit.cpp) and the census
 * (ppc-execute.cpp NsFlLane, which static_asserts against these).  Each has an
 * _ALT twin at id+1: an access whose host base differs from its block's own. */
enum { LANE_JIT_ARENA_SAME = 3, LANE_JIT_BLUE_SAME = 5, LANE_JIT_CANON_SAME = 7,
       DATA_LANES = 16 };
enum { HEADER_BYTES = 16 };         /* the 64-bit total lives in the 8 bytes below cells[0] */

/* One per-page counter array.  cells[page] counts accesses; *total() counts the
 * same accesses in one 64-bit cell, bumped by the SAME emitted sequence (or C
 * call), so drain() can prove it lost nothing: sum(drained) == total delta.
 * Anonymous mmap: only the 16 KiB host pages a lane actually touches become
 * resident, so 1 Mi counters cost a few hundred KiB, not 4 MiB. */
struct PageCounts {
	uint32_t *cells;
	void *map;
	uint64_t drained;       /* running sum of everything drain() has taken out */

	bool alloc()
	{
		if (cells)
			return true;
		const size_t bytes = (size_t)PAGES * 4u + HEADER_BYTES;
		void *m = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		if (m == MAP_FAILED)
			return false;
		map = m;
		cells = (uint32_t *)((uint8_t *)m + HEADER_BYTES);
		drained = 0;
		return true;
	}
	uint64_t *total() const { return (uint64_t *)((uint8_t *)cells - 8); }
	void note(uint32_t page_index) { ++cells[page_index]; ++*total(); }
};

/* Drain every non-zero cell: visit(page_index, count), then zero it.  Returns
 * the sum drained.  mincore() orders the scan (resident host pages first); the
 * rest are scanned only when the first pass came up short of the notes taken
 * since the last drain.  If mincore() fails the whole array is scanned.  The
 * caller's reconciliation (drained == *total()) is what certifies that nothing
 * was lost -- never this comment. */
/* Offline-test hook only (tools/fmc-lanes-core-test.cpp): when set, drain()
 * treats every host page as non-resident, which is what Darwin's mincore()
 * reports for a touched page it has compressed.  Nothing in the emulator sets it. */
inline bool &test_mincore_reports_nothing() { static bool v = false; return v; }

/* mincore()'s residency-vector type differs by host: Darwin declares `char *`,
 * Linux/glibc `unsigned char *`, and C++ will not convert one to the other
 * implicitly (the Linux CI runner rejected the Darwin spelling on #1988).  The
 * bytes mean the same on both, so the cast is chosen per platform here, once. */
inline int fmc_mincore(void *addr, size_t len, unsigned char *vec)
{
#if defined(__APPLE__)
	return mincore(addr, len, (char *)vec);
#else
	return mincore(addr, len, vec);
#endif
}

template <class Visit>
inline uint64_t drain(PageCounts &pc, Visit visit)
{
	if (!pc.cells)
		return 0;
	/* What must come out: everything noted since the last drain.  Read BEFORE
	 * the scan, so a concurrent note during an exit-time drain can only make
	 * the scan find more, never trigger a false full rescan. */
	const uint64_t expected = *pc.total() - pc.drained;
	const long page_sz = sysconf(_SC_PAGESIZE);   /* POSIX; getpagesize() is legacy on Linux */
	const size_t host_page = page_sz > 0 ? (size_t)page_sz : 4096u;
	const size_t bytes = (size_t)PAGES * 4u + HEADER_BYTES;
	const size_t npages = (bytes + host_page - 1) / host_page;
	unsigned char vec_small[512];
	unsigned char *vec = npages <= sizeof(vec_small) ? vec_small : NULL;
	bool have_vec = false;
	unsigned char *heap_vec = NULL;
	if (!vec) {
		heap_vec = (unsigned char *)mmap(NULL, npages, PROT_READ | PROT_WRITE,
		                                 MAP_PRIVATE | MAP_ANON, -1, 0);
		vec = heap_vec == (unsigned char *)MAP_FAILED ? NULL : heap_vec;
	}
	if (vec)
		have_vec = fmc_mincore(pc.map, bytes, vec) == 0;
	if (have_vec && test_mincore_reports_nothing())
		memset(vec, 0, npages);   /* offline test: model the L1 compressed-page case */
	uint64_t sum = 0;
	/* MEASURED 2026-09-24 (#1621 S0 run L1): Darwin's mincore() reports 0 for a
	 * page that was touched and then compressed or swapped under host memory
	 * pressure, so a residency-only skip lost ~0.005% of the notes in 15 of 26
	 * arrays (the per-array notes==drained reconciliation caught it).  So the
	 * mincore pass is only a fast path: if it drained less than `expected`, a
	 * second pass scans every host page it skipped. */
	for (int pass = 0; pass < 2; ++pass) {
	if (pass == 1 && (!have_vec || sum >= expected))
		break;
	for (size_t k = 0; k < npages; ++k) {
		if (have_vec && ((pass == 0) == (vec[k] == 0)))
			continue;
		const size_t byte_lo = k * host_page;
		const size_t byte_hi = byte_lo + host_page;
		size_t first = byte_lo <= HEADER_BYTES ? 0 : (byte_lo - HEADER_BYTES) / 4u;
		size_t last = byte_hi <= HEADER_BYTES ? 0 : (byte_hi - HEADER_BYTES) / 4u;
		if (last > PAGES)
			last = PAGES;
		for (size_t i = first; i < last; ++i) {
			const uint32_t c = pc.cells[i];
			if (!c)
				continue;
			pc.cells[i] = 0;
			sum += c;
			visit((uint32_t)i, c);
		}
	}
	}
	if (heap_vec && heap_vec != (unsigned char *)MAP_FAILED)
		munmap(heap_vec, npages);
	pc.drained += sum;
	return sum;
}

/* ---- the split-view census ------------------------------------------------
 * For each logical page, the first host frame key any lane served it at in the
 * current epoch, and the set of lanes that did.  A later lane on a DIFFERENT
 * key is a split (design §3.1: one guest page, two host frames).  A key of 0
 * means "frame unknown" and is never compared.  Epoch 0 is reserved (empty). */
struct SplitEntry {
	uint64_t key;
	uint32_t epoch;
	uint16_t lanes;     /* bit per lane id < 16 that served the page this epoch */
	uint8_t split;      /* 1 once a second key was seen this epoch */
	uint8_t first_lane;
};

struct SplitTable {
	SplitEntry *e;
	bool alloc()
	{
		if (e)
			return true;
		void *m = mmap(NULL, (size_t)PAGES * sizeof(SplitEntry), PROT_READ | PROT_WRITE,
		               MAP_PRIVATE | MAP_ANON, -1, 0);
		if (m == MAP_FAILED)
			return false;
		e = (SplitEntry *)m;
		return true;
	}
};

enum SplitNote { SPLIT_NONE = 0, SPLIT_NEW = 1, SPLIT_AGAIN = 2, SPLIT_UNKNOWN_KEY = 3 };

/* Returns SPLIT_NEW exactly once per (page, epoch): the first time a second,
 * different key arrives.  *first_lane / *first_key report the entry it split
 * against. */
inline int split_note(SplitTable &t, uint32_t page_index, uint64_t key, unsigned lane,
                      uint32_t epoch, unsigned *first_lane, uint64_t *first_key)
{
	if (key == 0)
		return SPLIT_UNKNOWN_KEY;
	SplitEntry &s = t.e[page_index];
	if (s.epoch != epoch) {
		s.epoch = epoch;
		s.key = key;
		s.lanes = (uint16_t)(1u << (lane & 15u));
		s.split = 0;
		s.first_lane = (uint8_t)lane;
		return SPLIT_NONE;
	}
	s.lanes |= (uint16_t)(1u << (lane & 15u));
	if (s.key == key)
		return SPLIT_NONE;
	if (first_lane) *first_lane = s.first_lane;
	if (first_key) *first_key = s.key;
	if (s.split)
		return SPLIT_AGAIN;
	s.split = 1;
	return SPLIT_NEW;
}

/* ---- host frame identity ----------------------------------------------------
 * The storage a host address reaches: (Mach VM object id, byte offset in that
 * object), folded to one 64-bit key at 4 KiB granularity.  Two host views that
 * mach_vm_remap(copy=FALSE) shares return the same key for the same byte;
 * separate allocations return different keys.  0 = could not tell.
 * WHY a kernel query and not our own map of which view aliases which: the
 * aliases are built by several independent paths (the NATMEM_EMU mirror, its
 * low-memory overlay when NS_M18_LOWMEM_COHERENT=0, the VM-shadow host alias,
 * the #1882 blue backing); a model of them is exactly the kind of assumption a
 * split census exists to check. */
inline uint64_t host_frame_key(const void *host)
{
#if defined(__APPLE__) && defined(__MACH__)
	mach_vm_address_t addr = (mach_vm_address_t)(uintptr_t)host;
	mach_vm_size_t size = 0;
	natural_t depth = 64;
	vm_region_submap_info_data_64_t info;
	mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
	const mach_vm_address_t want = addr;
	if (mach_vm_region_recurse(mach_task_self(), &addr, &size, &depth,
	                           (vm_region_recurse_info_t)&info, &count) != KERN_SUCCESS)
		return 0;
	if (want < addr || want >= addr + size || info.object_id == 0)
		return 0;
	const uint64_t off = (uint64_t)info.offset + (uint64_t)(want - addr);
	/* object ids are 32-bit; the 4 KiB frame index of a < 2^44 offset fits in 32. */
	return ((uint64_t)info.object_id << 32) ^ (off >> 12) ^ 0x8000000000000000ull;
#else
	(void)host;
	return 0;
#endif
}

/* Direct-mapped memo of host_frame_key() by host 4 KiB page, valid for one
 * epoch (a remap between epochs must not be read from a stale key). */
struct FrameKeyCache {
	enum { SLOTS = 4096 };
	uint64_t host_page[SLOTS];
	uint64_t key[SLOTS];
	uint32_t epoch[SLOTS];
	uint64_t queries, misses, failures;
	uint64_t lookup(const void *host, uint32_t ep)
	{
		const uint64_t hp = (uint64_t)(uintptr_t)host >> 12;
		const unsigned i = (unsigned)((hp * 0x9E3779B97F4A7C15ull) >> 52) & (SLOTS - 1u);
		++queries;
		if (epoch[i] == ep && host_page[i] == hp)
			return key[i];
		++misses;
		const uint64_t k = host_frame_key((const void *)(uintptr_t)(hp << 12));
		if (!k)
			++failures;
		host_page[i] = hp;
		key[i] = k;
		epoch[i] = ep;
		return k;
	}
};

/* ---- IBAT hit (instruction side) -------------------------------------------
 * bat[] is SPR 528..543 order: [0..7] = IBAT0U,IBAT0L..IBAT3U,IBAT3L.  A BAT
 * matches when Vs or Vp is set and the EA's block-effective bits equal BEPI
 * under the BL mask.  Used only to NAME the source of a fetch translation
 * (bat vs pte); the translation itself is paged_mmu_translate_instruction(). */
inline bool ibat_hit(const uint32_t bat[16], uint32_t ea, uint32_t *pa)
{
	for (unsigned i = 0; i < 4; ++i) {
		const uint32_t u = bat[2 * i], l = bat[2 * i + 1];
		if ((u & 3u) == 0)
			continue;
		const uint32_t bl = (u >> 2) & 0x7ffu;
		const uint32_t mask = ~(bl << 17) & 0xfffe0000u;
		if ((ea & mask) != (u & mask))
			continue;
		if (pa)
			*pa = (l & mask) | (ea & ~mask);
		return true;
	}
	return false;
}

/* ---- EA regions (the #1976 regions, testable here) ------------------------- */
enum { REG_LOW = 0, REG_NKWIN, REG_RAM, REG_RAMTOP, REG_ABOVE_RAM, REG_OTHER, REGS };
inline unsigned region_of(uint32_t page, uint64_t ram_top)
{
	const uint64_t top_band = ram_top > 0x400000u ? ram_top - 0x400000u : 0u;
	if (page < 0x00eff000u) return REG_LOW;
	if (page < 0x01000000u) return REG_NKWIN;
	if (page < top_band) return REG_RAM;
	if (page < ram_top) return REG_RAMTOP;
	if (page < 0x40000000u) return REG_ABOVE_RAM;
	return REG_OTHER;
}

/* ---- known-answer anchors: the per-lane in-window positive control -----------
 * A lane's zero is a measurement only if the lane's OWN in-window traffic was
 * classified correctly somewhere the right answer is known in advance.  #1988
 * used one such place, logical page 0 -> physical 0x4000, and it left
 * ijit-natmem, ijit-handoff, both jit-*-alt lanes and hle-res-fast UNMEASURED
 * (#1621 S0 L6/L7): their traffic simply never touched page 0 (ijit's page-0
 * accesses go through the EMU aperture; the alt lanes touch only the forge page).
 * So each classified page is checked against every anchor whose domain holds it:
 *
 *  PAGE0      logical 0 -> REMAP to 0x00004000 (the #1976 decoder control's page).
 *  LOW_SHIFT  logical [0x1000, 0x00bfc000) -> REMAP to page + 0x4000, from the page
 *             list or a PTE.  The NK builds low memory from the Trampoline's bank
 *             table, which starts at 0x4000 (design I1621 §0/§3.2, VERIFIED on
 *             the T13 PTE decode and the QEMU oracle).  The domain ends where the
 *             bank table's first gap moves the shift to +0x25c000.
 *  ARENA_BAT  [0x68000000, 0x68100000) -> REMAP via a BAT to 0x00f00000 + offset
 *             (the guest's own DBAT/IBAT for the emulator image; design §2.4).
 *  FORGE      [0x68ff4000, 0x69000000) -> UNMAPPED (our forge KDP/EDP/IRP pages,
 *             outside every guest BAT; design §2.4, census V2 `68fff000`).
 *  PTE_PL     any page served by an HTAB PTE whose NK page-list entry is
 *             resident -> the PTE's frame equals the page-list frame.  The NK
 *             installs PTEs from that list, so two independent structures must
 *             agree; this is the anchor for lanes whose traffic is PTE-served.
 *
 * WHY (plain).  "The lane saw page 0" was one known answer; a lane that never
 * touches page 0 could not prove its zeros.  Five known answers cover every lane
 * that carries traffic, and each can FAIL: a page in an anchor's domain that
 * classifies otherwise is counted as a contradiction, not ignored.
 *
 * WHAT THIS DOES NOT ESTABLISH.  An anchor proves the lane's notes reached the
 * classifier in the window with the right page number and that the classifier
 * read the live map correctly for that page.  It does not prove the lane's
 * OTHER pages were classified correctly, and LOW_SHIFT/ARENA_BAT/FORGE are facts
 * about this ROM family's layout, not laws: a contradiction there is data about
 * the map (reported), and only the anchor that witnesses a lane must be free of
 * contradictions.  UNDECIDABLE is never a contradiction (the map was unreadable,
 * which the decoder control and the UNDECIDABLE count report separately). */
enum { CLS_IDENTITY = 0, CLS_REMAP, CLS_NONRESIDENT, CLS_UNMAPPED, CLS_UNDECIDABLE };
enum { SRC_BAT = 0, SRC_PTE, SRC_PAGELIST, SRC_NONE };
enum { ANCHOR_PAGE0 = 0, ANCHOR_LOW_SHIFT, ANCHOR_ARENA_BAT, ANCHOR_FORGE, ANCHOR_PTE_PL, ANCHORS };
enum { PL_UNCOVERED = -2, PL_UNDECIDABLE = -1, PL_NONRESIDENT = 0, PL_FRAME = 1 };
inline const char *anchor_name(int a)
{
	static const char *const n[ANCHORS] = { "page0", "low_shift", "arena_bat", "forge", "pte_pl" };
	return (unsigned)a < (unsigned)ANCHORS ? n[a] : "none";
}
/* Sets bit a of *agree or *contra for every anchor whose domain holds `page`.
 * pl_state/pl_frame: the NK page list's verdict for the page (PL_*), consulted
 * only for PTE_PL. */
inline void anchor_eval(uint32_t page, int cls, int src, uint32_t pa, int pl_state,
                        uint32_t pl_frame, unsigned *agree, unsigned *contra)
{
	*agree = 0; *contra = 0;
	if (cls == CLS_UNDECIDABLE)
		return;
	if (page == 0) {
		if (cls == CLS_REMAP && pa == 0x4000u) *agree |= 1u << ANCHOR_PAGE0;
		else *contra |= 1u << ANCHOR_PAGE0;
	} else if (page < 0x00bfc000u) {
		if (cls == CLS_REMAP && pa == page + 0x4000u && (src == SRC_PAGELIST || src == SRC_PTE))
			*agree |= 1u << ANCHOR_LOW_SHIFT;
		else
			*contra |= 1u << ANCHOR_LOW_SHIFT;
	} else if (page >= 0x68000000u && page < 0x68100000u) {
		if (cls == CLS_REMAP && src == SRC_BAT && pa == page - 0x68000000u + 0x00f00000u)
			*agree |= 1u << ANCHOR_ARENA_BAT;
		else
			*contra |= 1u << ANCHOR_ARENA_BAT;
	} else if (page >= 0x68ff4000u && page < 0x69000000u) {
		if (cls == CLS_UNMAPPED) *agree |= 1u << ANCHOR_FORGE;
		else *contra |= 1u << ANCHOR_FORGE;
	}
	if (src == SRC_PTE && (cls == CLS_REMAP || cls == CLS_IDENTITY) && pl_state == PL_FRAME) {
		if (pl_frame == pa) *agree |= 1u << ANCHOR_PTE_PL;
		else *contra |= 1u << ANCHOR_PTE_PL;
	}
}
/* The anchor that witnesses a lane: the one with the most agreeing in-window
 * accesses among those with NO contradiction.  -1 = none (the zero rule then
 * prints the lane's zeros as UNMEASURED). */
inline int anchor_witness(const uint64_t agree[ANCHORS], const uint64_t contra[ANCHORS])
{
	int best = -1;
	for (int a = 0; a < ANCHORS; ++a)
		if (agree[a] > 0 && contra[a] == 0 && (best < 0 || agree[a] > agree[best]))
			best = a;
	return best;
}

/* ---- the zero rule -----------------------------------------------------------
 * A lane's zero is a measurement only when the lane carried traffic IN THE
 * WINDOW, its in-band positive control reproduced there, the page-list decoder
 * control passed, and no access went unclassified for want of budget.  Any
 * other zero is printed as UNMEASURED with the first failing reason, never 0
 * (HOW-WE-WORK: a witness must be live in the window the claim covers). */
enum Verdict {
	MEASURED = 0,
	UNMEASURED_NO_TRAFFIC,
	UNMEASURED_DECODER,
	UNMEASURED_NO_WITNESS,
	UNMEASURED_BUDGET,
	VERDICTS
};
inline const char *verdict_name(int v)
{
	static const char *const n[VERDICTS] = {
		"MEASURED", "UNMEASURED(no in-window traffic)",
		"UNMEASURED(decoder control failed)", "UNMEASURED(positive control not reproduced)",
		"UNMEASURED(walk budget exhausted)" };
	return (unsigned)v < (unsigned)VERDICTS ? n[v] : "UNMEASURED(?)";
}
inline int zero_rule(uint64_t in_window, bool decoder_ok, bool witness_ok, bool budget_hit)
{
	if (in_window == 0) return UNMEASURED_NO_TRAFFIC;
	if (!decoder_ok) return UNMEASURED_DECODER;
	if (!witness_ok) return UNMEASURED_NO_WITNESS;
	if (budget_hit) return UNMEASURED_BUDGET;
	return MEASURED;
}
/* Render one class count under the rule: a non-zero count is always printed (a
 * positive count needs no witness to be a lower bound); a zero is printed as 0
 * only when the lane's verdict is MEASURED. */
inline const char *count_text(char *buf, size_t n, uint64_t v, int verdict)
{
	if (v == 0 && verdict != MEASURED) {
		snprintf(buf, n, "UNMEASURED");
		return buf;
	}
	snprintf(buf, n, "%llu", (unsigned long long)v);
	return buf;
}
inline const char *reconcile(uint64_t a, uint64_t b)
{
	return a == b ? "MATCH" : "MISMATCH";
}

/* ---- a reconciliation read on the thread that writes both sides --------------
 * WHY (technical).  The exit report runs on the dump thread while the CPU thread
 * may still be retiring work, and two relaxed counters read from another thread
 * can be seen out of order.  MEASURED 2026-09-24, #1621 S0 L6/L7: the exit-time
 * do_interpret check read the census 6 and 3 iterations BEHIND LANE_INTERP_INSN
 * and voided fetch-interp-direct as a partition, while L1 and L4, read at a
 * quiescent moment, matched exactly.  So the scored check is taken ON the CPU
 * thread, at every epoch drain, where no increment can be in flight between the
 * two reads; the exit read is kept as a descriptive bracket only.
 * WHY (plain).  Compare the two counters where both are standing still.
 * NOT ESTABLISHED: a snapshot certifies the counts up to the LAST drain; the
 * exit tail after it is covered only by the bracket. */
struct PairSnap {
	uint64_t checks, mismatches, last_a, last_b, last_t_ms, bad_a, bad_b, bad_t_ms;
	void take(uint64_t a, uint64_t b, uint64_t t_ms)
	{
		++checks;
		last_a = a; last_b = b; last_t_ms = t_ms;
		if (a != b) {
			if (!mismatches) { bad_a = a; bad_b = b; bad_t_ms = t_ms; }
			++mismatches;
		}
	}
	const char *verdict() const
	{
		return checks == 0 ? "NEVER-RAN" : mismatches ? "MISMATCH" : "MATCH";
	}
};

}  /* namespace fmc */

#endif
