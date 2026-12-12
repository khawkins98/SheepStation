/*
 *  s1_lowmem_view.h - #1621 S1a: the emulator-independent core of the static
 *  low-memory translation (NS_M18_BLUE_VIEW=low, default OFF, VM-off only).
 *  Header-only so the offline test (SheepShaver/tools/test_s1_lowmem_core.py)
 *  compiles the SAME rules the emulator runs, and mutates them to prove the
 *  test can fail.
 *
 *  WHY (technical).  The NanoKernel builds guest-logical low memory from the
 *  Trampoline's bank table, which starts at physical 0x4000, so every logical
 *  page in [0, 0x00bfc000) lives on physical page + 0x4000 (design
 *  docs/newworld-boot/I1621-TRANSLATION-DESIGN.md §0, §3.2; VERIFIED on the T13
 *  PTE decode, the #1151 page-list census and the QEMU oracle).  Every lane has
 *  served those accesses FLAT (logical == physical) -- the #1621 BLIND-REMAP,
 *  194 M of the 198 M arena accesses the census counted.  The shift is exactly
 *  one 16 KiB host page, so one mach_vm_remap can alias the whole piece: the
 *  NATMEM_EMU view's [0, 0x00bfc000) is remapped onto NATMEM [0x4000,
 *  0x00c00000), its displaced 16 KiB tail [0x00bfc000, 0x00c00000) gets a
 *  private block, and every lane uses that view for an MSR[DR]=1 (or IR=1)
 *  access below LOW_END, and physical NATMEM for DR=0 (IR=0).
 *  WHY (plain).  Blue's low memory really lives 16 KiB higher than we have been
 *  putting it; this moves every lane there at once, so no lane disagrees.
 *
 *  WHAT THIS DOES NOT ESTABLISH.
 *   - It is a STATIC alias.  It is correct only while the guest's own map keeps
 *     every low page resident at page + 0x4000; verify_low_map() is the
 *     fail-stop that checks exactly that, and it runs periodically, not per
 *     access (a change between two checks is served stale for that long).
 *   - It is VM-OFF ONLY.  VM on pages memory out, and the VM shadow's private
 *     subpage tail disagrees with this alias (#1621 check (i)); the interlock
 *     makes each refuse the other.
 *   - The tail [SHIFT_END, LOW_END) is served from a private block, which is
 *     consistent across lanes but is NOT the tail's real frame (+0x25c000 on the
 *     live bank table): a real-mode or device access to that frame is not seen.
 *   - R/C and PP are not modelled (as flat serving did not model them).
 */
#ifndef NS_S1_LOWMEM_VIEW_H
#define NS_S1_LOWMEM_VIEW_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

namespace s1 {

enum : uint32_t {
	LOW_END   = 0x00c00000u,   /* translated range [0, LOW_END) */
	SHIFT_END = 0x00bfc000u,   /* [0, SHIFT_END) -> physical + SHIFT */
	SHIFT     = 0x00004000u,   /* the bank table's first bank starts here */
	TAIL_LO   = SHIFT_END,     /* [TAIL_LO, LOW_END) -> a private block */
	PAGE      = 0x1000u,
	MSR_DR    = 0x10u,
	MSR_IR    = 0x20u,
};
static_assert(SHIFT == 0x4000u && (SHIFT_END + SHIFT) == LOW_END,
              "the shifted piece must end exactly where the translated range ends");

/* ---- the per-access rule, shared by every lane ------------------------------
 * View for a data access: 1 = the S1 alias (translated), 0 = physical NATMEM,
 * -1 = outside S1 (the lane's existing route applies).  The range test is on
 * the FIRST byte; the alias view mirrors NATMEM above LOW_END, so an access
 * that straddles LOW_END reads the flat bytes past it, as every lane does. */
inline int data_view(uint32_t ea, uint32_t msr)
{
	if (ea >= LOW_END)
		return -1;
	return (msr & MSR_DR) ? 1 : 0;
}
inline int fetch_view(uint32_t pc, uint32_t msr)
{
	if (pc >= LOW_END)
		return -1;
	return (msr & MSR_IR) ? 1 : 0;
}
/* A PC-keyed cache (decode cache, legacy JIT blocks) may hold a low PC's block
 * only as the IR=1 translation (fetched through the alias).  IR=0 code at a low
 * PC -- the PPC exception vectors, the Trampoline before the NK -- names the
 * PHYSICAL bytes of the same PC, so it must run uncached. */
inline bool fetch_bypasses_cache(uint32_t pc, uint32_t msr)
{
	return fetch_view(pc, msr) == 0;
}
/* A direct chain skips the dispatcher's IR test, so a low target may be chained
 * only from a block that itself starts at a low PC: such a block was
 * translated at IR=1 (IR=0 low PCs never reach the translator) and cannot reach
 * a chained exit with IR changed (mtmsr, rfi and sc leave through the
 * unchained inline-interpreter exit).  Every other edge into low memory returns
 * to the dispatcher. */
inline bool chain_forbidden(uint32_t owner_pc, uint32_t next_pc)
{
	return next_pc < LOW_END && owner_pc >= LOW_END;
}
/* Where the alias puts logical `ea` (ea < LOW_END): the physical address for
 * the shifted piece, or TAIL (the private block, which has no physical address). */
enum : uint32_t { TAIL = 0xffffffffu };
inline uint32_t alias_pa(uint32_t ea)
{
	if (ea < SHIFT_END) return ea + SHIFT;
	if (ea < LOW_END) return TAIL;
	return ea;
}

/* ---- #1621 S3 PR1 (NS_M18_XLATE): may a CPU lane serve this translated frame? --
 * Under XLATE the interpreter and the in-handler HLE accessor serve a DR=1/IR=1
 * low access at the frame the guest's live map names, while host code outside a
 * DR=1 handler (the tick thread's Ticks, the XLM_* block, the 68k seeds) keeps
 * the STATIC view: flat (physical == logical) until this alias is active, the
 * alias after.  WHY (technical): design §3.1, one guest page must have one host
 * frame on every lane, and the host-thread writers cannot use the CPU-thread
 * TLB.  WHY (plain): the timer thread and the CPU must bump the same Ticks.
 * Returns true when the CPU's frame `pa` for logical `ea` is the static view's
 * frame. A mismatch requires activation or a fail-stop in the kernel context.
 * Only interpreter data may use a distinct foreign LE frame, after a fresh
 * permission and host-pointer check in guest_xlate_foreign_low_matches.  NOT established here: anything about the
 * tail [SHIFT_END, LOW_END) once the alias is active -- its host side is a
 * private block with no physical frame, so CPU frames there are accepted and a
 * host tail access fail-stops instead (vm.hpp). */
inline bool xlate_low_consistent(uint32_t ea, uint32_t pa, bool alias_active)
{
	if (ea >= LOW_END)
		return true;
	if (!alias_active)
		return pa == ea;
	if (ea >= SHIFT_END)
		return true;
	return pa == ea + SHIFT;
}

/* ---- the fail-stop: does the guest's own map still agree with the alias? ----
 * Callbacks read the live map (the emulator's wrappers of the NK FlatPageList
 * decode and the architectural BAT/SR/PTE walk).  pagelist() returns the fmc
 * PL_* codes: -2 uncovered, -1 undecidable, 0 non-resident, 1 frame. */
enum { PL_UNCOVERED = -2, PL_UNDECIDABLE = -1, PL_NONRESIDENT = 0, PL_FRAME = 1 };
enum { XL_NONE = 0, XL_BAT = 1, XL_PTE = 2 };
struct LowMapProbe {
	int (*pagelist)(void *ctx, uint32_t page, uint32_t *frame);
	/* 0 = no translation; XL_BAT / XL_PTE with *pa set */
	int (*translate)(void *ctx, uint32_t page, uint32_t *pa);
	void *ctx;
};
enum VerifyResult {
	VERIFY_PASS = 0,
	VERIFY_NOT_READY,      /* the page list is unreadable: nothing to compare yet */
	VERIFY_NONRESIDENT,    /* a low page is paged out */
	VERIFY_MOVED,          /* the page list maps a low page elsewhere */
	VERIFY_XLATE_MOVED,    /* a BAT or PTE maps a low page elsewhere */
	VERIFY_UNCOVERED,      /* the page list does not reach a low page */
	VERIFY_RESULTS
};
inline const char *verify_name(int r)
{
	static const char *const n[VERIFY_RESULTS] = {
		"PASS", "NOT-READY", "NONRESIDENT", "MOVED", "XLATE-MOVED", "UNCOVERED" };
	return (unsigned)r < (unsigned)VERIFY_RESULTS ? n[r] : "?";
}
struct VerifyReport {
	int result;
	uint32_t pages;          /* shifted pages checked */
	uint32_t pl_frames;      /* of them, page-list frames == page + SHIFT */
	uint32_t bat_agree, pte_agree;
	uint32_t bad_page, bad_frame;
	int bad_src;             /* XL_* for XLATE-MOVED, PL_* otherwise */
	uint32_t tail_frame[4];  /* page-list frames of the tail pages (info only) */
	int tail_state[4];
};
/* Walk every page of [0, SHIFT_END).  The first disagreement decides; the
 * caller fail-stops on anything but PASS or NOT_READY. */
inline VerifyReport verify_low_map(const LowMapProbe &p)
{
	VerifyReport r = {};
	r.result = VERIFY_PASS;
	for (uint32_t page = 0; page < SHIFT_END; page += PAGE) {
		uint32_t frame = 0;
		const int pl = p.pagelist(p.ctx, page, &frame);
		if (pl == PL_UNDECIDABLE) {
			r.result = VERIFY_NOT_READY;
			r.bad_page = page; r.bad_src = pl;
			return r;
		}
		++r.pages;
		if (pl != PL_FRAME) {
			r.result = pl == PL_NONRESIDENT ? VERIFY_NONRESIDENT : VERIFY_UNCOVERED;
			r.bad_page = page; r.bad_src = pl;
			return r;
		}
		if (frame != page + SHIFT) {
			r.result = VERIFY_MOVED;
			r.bad_page = page; r.bad_frame = frame; r.bad_src = pl;
			return r;
		}
		++r.pl_frames;
		uint32_t pa = 0;
		const int xl = p.translate(p.ctx, page, &pa);
		if (xl != XL_NONE) {
			if ((pa & ~(PAGE - 1u)) != page + SHIFT) {
				r.result = VERIFY_XLATE_MOVED;
				r.bad_page = page; r.bad_frame = pa & ~(PAGE - 1u); r.bad_src = xl;
				return r;
			}
			if (xl == XL_BAT) ++r.bat_agree; else ++r.pte_agree;
		}
	}
	for (unsigned i = 0; i < 4; ++i) {
		uint32_t frame = 0;
		r.tail_state[i] = p.pagelist(p.ctx, TAIL_LO + i * PAGE, &frame);
		r.tail_frame[i] = frame;
	}
	return r;
}
inline bool verify_fail_stops(int result)
{
	return result != VERIFY_PASS && result != VERIFY_NOT_READY;
}

/* ---- the interlock -----------------------------------------------------------
 * S1 arms only if every lane that can execute on this run either translates
 * the low range or cannot run.  One lane that would still serve low memory
 * flat puts one guest page on two host frames -- worse than flat serving
 * (design §3.1: I1882 T1 measured exactly that split). */
enum LaneState {
	LANE_TRANSLATES = 0,   /* uses the alias for DR=1/IR=1 low accesses */
	LANE_WALKS,            /* translates through the guest's own BAT/PTE walk */
	LANE_PHYSICAL,         /* physical by design (DR=0 / emulator-owned) */
	LANE_DISJOINT,         /* acts only outside [0, LOW_END) */
	LANE_NOT_RUNNING,      /* cannot execute on this run */
	LANE_BLOCKS,           /* would serve low memory flat: S1 must refuse */
	LANE_STATES
};
inline const char *lane_state_name(int s)
{
	static const char *const n[LANE_STATES] = {
		"translates", "walks", "physical", "disjoint", "not-running", "BLOCKS" };
	return (unsigned)s < (unsigned)LANE_STATES ? n[s] : "?";
}
struct LaneRow {
	const char *name;
	int state;
	const char *why;
};
/* Returns true when S1 may arm; *first_block names the first blocking row. */
inline bool interlock_admits(const LaneRow *rows, unsigned n, int *first_block)
{
	*first_block = -1;
	for (unsigned i = 0; i < n; ++i)
		if (rows[i].state == LANE_BLOCKS || (unsigned)rows[i].state >= (unsigned)LANE_STATES) {
			*first_block = (int)i;
			return false;
		}
	return n > 0;   /* an empty lane list is an abstention, never an admission */
}
/* A range owned by another treatment (e.g. the #1882 split) is disjoint from
 * S1 only if it is empty (not armed) or starts at or above LOW_END. */
inline bool range_disjoint(uint32_t lo, uint32_t span)
{
	return span == 0 || lo >= LOW_END;
}

}  /* namespace s1 */

#endif
