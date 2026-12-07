/*
 *  ns_fault_handoff.h - #1603 post-probe fault hand-off trajectory ring (pure logic)
 *
 *  WHY (technical): with NS_M18_ARENA_PAST_RAM_FAULT=1 the ROM $FE07 probe
 *  (`lbz r4,0(r3)` at arena 0x6806e3f8) now takes a real DSI, the NK MemRetry
 *  re-faults at 0x00f15c90, and then the guest goes silent (qF1, 2026-09-16):
 *  no further DSI, no $FE06 selector, no SIGSEGV.  Every existing instrument is
 *  a sink; none says which NK/emulator routine ran after the fourth DSI.  This
 *  ring latches on the first post-publish probe DSI and records the next
 *  distinct PPC block PCs (canonical-ijit + interpreter lanes) and distinct 68k
 *  PCs (r24 in the arena interpreter), plus every hit on a fixed set of named
 *  NK hand-off routines, so the exit report names where the fault went.
 *
 *  WHY (plain): the fix made the storm stop, but the fault disappears between
 *  the NanoKernel and ptch 420.  This records the path it took instead of
 *  guessing from what did not happen.
 *
 *  Scope limits, deliberate:
 *   - PPC entries are BLOCK entries in the ijit lane (one per dispatch), not
 *     instructions.  A landmark that sits mid-block is invisible there; every
 *     landmark below is a branch target in the 9.0.1 v02.27 NK, so it starts a
 *     block, but that is a property of this ROM, not a guarantee.
 *   - Distinctness is by (lane, pc) for PPC and by r24 for 68k.  A loop shows
 *     once in the distinct table; the TAIL ring shows the terminal loop.
 *   - Budgets are fixed (512 + 512 distinct, 64 tail, 8 per landmark).  An
 *     overflow is counted, never silently dropped.
 *   - Nothing here reads or writes guest state; callers supply the values.
 *
 *  Unit-tested by src/machine/test_ns_fault_handoff.cpp.
 *
 *  Consolidated onto main from diag/1603-fault-handoff (f72a85163, 3e9da59e3,
 *  9fd48e411, 9aa661ea2) as OBSERVATION ONLY.  The branch's diagnostic copy gates
 *  (NS_FAULT_HANDOFF_EXC_CB_TO_FORGE, NS_FAULT_HANDOFF_TRAPTABLE_TO_FORGE) and their
 *  cell list were deliberately not ported: they write the forge ContextBlock, and
 *  #1642's NS_M18_EDP_REDIRECT refuses them as second writers.  NS_HO_CB_TRAPTABLE_CELL
 *  below is kept only as the offset the exit report READS.
 */
#ifndef NS_FAULT_HANDOFF_H
#define NS_FAULT_HANDOFF_H

#include <cstdint>
#include <cstddef>
#include <cstring>

enum NsHandoffLane { NS_HO_LANE_IJIT = 0, NS_HO_LANE_INTERP = 1, NS_HO_LANE_ARENA68K = 2, NS_HO_LANE_DSI = 3 };

struct NsHandoffRec {
	uint64_t seq;          /* note index since latch (0 = the latch itself)  */
	uint64_t ms;           /* ms since latch                                 */
	uint32_t lane, pc, r24, msr, srr0, srr1, dar, dsisr, sprg0, r1, r3, r8, lr, aux;
};

/* Named NK / emulator hand-off routines (9.0.1 v02.27 NK at phys 0x00f10000,
 * ROM 0x50310000; names matched to elliotnunn/powermac-rom NKInterrupts.s by
 * instruction sequence against the md1-r2 dump, 2026-09-16). */
struct NsHandoffLandmark { uint32_t pc; const char *name; };
static const NsHandoffLandmark ns_handoff_landmarks[] = {
	{ 0x00f132c0u, "DataStorageInt" },
	{ 0x00f135a0u, "MRDataStorageInt" },
	{ 0x00f12980u, "ExceptionMemRetried(r8=code,aux=EWA.Enables)" },
	{ 0x00f12a28u, "LetBlueHandleOwnException" },
	{ 0x00f12fdcu, "UnhandledDataFault" },
	{ 0x00f12af8u, "IntReturnToSystemContext" },
	{ 0x00f12dd4u, "SuspendBlueTask" },
	{ 0x00f12ed8u, "SuspendBlueTask@no_exception_handler" },
	{ 0x00f12960u, "IntPanicIsland" },
	{ 0x00f19df8u, "NK-idle-loop" },
	{ 0x6806d440u, "ECB.ExceptionHandler(emulator,e904-written)" },
	{ 0x6806e8c0u, "KDP+0x648-trap-table/emulator-entry" },
	{ 0x6806e3f8u, "$FE07-probe" },
};
static const unsigned NS_HO_LANDMARKS = sizeof(ns_handoff_landmarks) / sizeof(ns_handoff_landmarks[0]);

static inline int ns_handoff_landmark_index(uint32_t pc)
{
	for (unsigned i = 0; i < NS_HO_LANDMARKS; ++i)
		if (ns_handoff_landmarks[i].pc == pc) return (int)i;
	return -1;
}

enum { NS_HO_DISTINCT = 512, NS_HO_TAIL = 64, NS_HO_PER_LANDMARK = 8, NS_HO_SET = 4096, NS_HO_DSI = 64 };

struct NsHandoffRing {
	uint64_t notes;                        /* live witness: every note after latch */
	uint64_t notes_by_lane[4];
	uint64_t ppc_overflow, m68k_overflow, dsi_overflow, set_full;
	unsigned ppc_n, m68k_n, dsi_n, tail_head, tail_n;
	uint32_t last_r24;
	uint64_t set_key[NS_HO_SET];           /* 0 = empty; key = (tag<<32)|pc, tag>=1 */
	NsHandoffRec ppc[NS_HO_DISTINCT], m68k[NS_HO_DISTINCT], dsi[NS_HO_DSI], tail[NS_HO_TAIL];
	uint64_t lm_hits[NS_HO_LANDMARKS];
	NsHandoffRec lm[NS_HO_LANDMARKS][NS_HO_PER_LANDMARK];
};

static inline void ns_handoff_reset(NsHandoffRing *r) { memset(r, 0, sizeof(*r)); }

/* Returns true if the key was newly inserted. A full set answers "seen" and
 * counts set_full, so a saturated table under-reports distinct PCs loudly. */
static inline bool ns_handoff_insert(NsHandoffRing *r, uint32_t tag, uint32_t pc)
{
	const uint64_t key = ((uint64_t)tag << 32) | pc;
	uint32_t h = (pc * 2654435761u) ^ (tag * 40503u);
	for (unsigned probe = 0; probe < NS_HO_SET; ++probe) {
		uint64_t *slot = &r->set_key[(h + probe) & (NS_HO_SET - 1)];
		if (*slot == key) return false;
		if (*slot == 0) { *slot = key; return true; }
	}
	r->set_full++;
	return false;
}

/* One note. The caller fills rec (pc, lane, registers); seq is assigned here. */
static inline void ns_handoff_note(NsHandoffRing *r, NsHandoffRec rec)
{
	rec.seq = r->notes++;
	if (rec.lane < 4) r->notes_by_lane[rec.lane]++;
	r->tail[r->tail_head] = rec;
	r->tail_head = (r->tail_head + 1) % NS_HO_TAIL;
	if (r->tail_n < NS_HO_TAIL) r->tail_n++;
	const int li = ns_handoff_landmark_index(rec.pc);
	if (li >= 0 && rec.lane != NS_HO_LANE_DSI) {
		if (r->lm_hits[li] < NS_HO_PER_LANDMARK) r->lm[li][r->lm_hits[li]] = rec;
		r->lm_hits[li]++;
	}
	if (rec.lane == NS_HO_LANE_DSI) {
		if (r->dsi_n < NS_HO_DSI) r->dsi[r->dsi_n++] = rec; else r->dsi_overflow++;
		return;
	}
	if (rec.lane == NS_HO_LANE_ARENA68K) {
		if (rec.r24 == r->last_r24 && r->notes > 1) return;
		r->last_r24 = rec.r24;
		if (!ns_handoff_insert(r, 3u, rec.r24)) return;
		if (r->m68k_n < NS_HO_DISTINCT) r->m68k[r->m68k_n++] = rec; else r->m68k_overflow++;
		return;
	}
	if (!ns_handoff_insert(r, rec.lane + 1u, rec.pc)) return;
	if (r->ppc_n < NS_HO_DISTINCT) r->ppc[r->ppc_n++] = rec; else r->ppc_overflow++;
}

/* Tail in chronological order: i = 0 is the oldest retained record. */
static inline const NsHandoffRec *ns_handoff_tail_at(const NsHandoffRing *r, unsigned i)
{
	if (i >= r->tail_n) return NULL;
	const unsigned start = (r->tail_head + NS_HO_TAIL - r->tail_n) % NS_HO_TAIL;
	return &r->tail[(start + i) % NS_HO_TAIL];
}

static inline uint32_t ns_handoff_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint16_t ns_handoff_be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

/* 68k exception frames that carry a given fault address.
 *   $B (68020/030 long bus error): SR +0, PC +2, fmt/vec +6, fault address +0x10.
 *   $7 (68040 access error):       fault address +0x14.
 *   $E (the NK's emulator page-fault frame, md1-r2 at 0f71dee8): fmt/vec e05c,
 *      marker 0x1300 at +0x14, DAR at +0x4c.
 * A match only proves the bytes are shaped like a frame; the report prints
 * them raw so a coincidence can be judged. Even offsets only (68k stacks). */
enum NsHandoffFrameKind { NS_HO_FRAME_B = 0xb, NS_HO_FRAME_7 = 0x7, NS_HO_FRAME_E = 0xe };
struct NsHandoffFrameHit { uint32_t frame; uint32_t kind; uint16_t fmtvec; };

static inline unsigned ns_handoff_scan_frames(const uint8_t *ram, size_t n, uint32_t fault,
                                              NsHandoffFrameHit *out, unsigned cap, uint64_t *raw_hits)
{
	unsigned k = 0;
	*raw_hits = 0;
	if (n < 4) return 0;
	for (size_t off = 0; off + 4 <= n; off += 2) {
		if (ns_handoff_be32(ram + off) != fault) continue;
		(*raw_hits)++;
		struct { uint32_t delta, kind; } shapes[] = { {0x10, NS_HO_FRAME_B}, {0x14, NS_HO_FRAME_7}, {0x4c, NS_HO_FRAME_E} };
		for (unsigned s = 0; s < 3; ++s) {
			if (off < shapes[s].delta) continue;
			const size_t f = off - shapes[s].delta;
			const uint16_t fv = ns_handoff_be16(ram + f + 6);
			if ((uint32_t)(fv >> 12) != shapes[s].kind) continue;
			if (shapes[s].kind == NS_HO_FRAME_E && ns_handoff_be16(ram + f + 0x14) != 0x1300) continue;
			if (k < cap) { out[k].frame = (uint32_t)f; out[k].kind = shapes[s].kind; out[k].fmtvec = fv; }
			k++;
		}
	}
	return k;
}

/* NK console log lines from the "Blue task suspended/terminated ... srr1/0 " log
 * calls.  The NK code holds the literal followed by a NUL; a logged line has a
 * hex digit after "srr1/0 ".  Returns match count; offsets of the first cap. */
static inline unsigned ns_handoff_scan_console(const uint8_t *ram, size_t n, uint32_t *out, unsigned cap)
{
	static const char needle[] = "Blue task ";
	static const char tailpat[] = "srr1/0 ";
	const size_t nl = sizeof(needle) - 1, tl = sizeof(tailpat) - 1;
	unsigned k = 0;
	for (size_t off = 0; off + nl <= n; ++off) {
		if (ram[off] != 'B' || memcmp(ram + off, needle, nl) != 0) continue;
		size_t end = off + nl;
		while (end + tl < n && end - off < 160 && ram[end] >= 0x20 && ram[end] < 0x7f &&
		       memcmp(ram + end, tailpat, tl) != 0)
			end++;
		if (end + tl >= n || memcmp(ram + end, tailpat, tl) != 0) continue;
		const uint8_t c = ram[end + tl];
		const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
		if (!hex) continue;
		if (k < cap) out[k] = (uint32_t)off;
		k++;
	}
	return k;
}

/* ---- 68k-side landmarks inside ptch 420 (added after H3b, 2026-09-16; r24 rule fixed after H5) ----
 * WHY (technical): H3b's distinct-r24 ring showed vector 2 reach ptch 420 +0x4448 and
 * +0x0008 return 0 after the +0xdc2 region lookup, but a distinct-first ring cannot count
 * repeats or say which exit fired on a later fault.  These regions are PAYLOAD OFFSETS of
 * the 31,776-byte ptch 420 (docs/newworld-boot/I1151-PTCH420-VM-ENGINE-DISASM.txt); the
 * payload base is run-local, so the caller derives it from the live vector-2 target and
 * must verify the handler bytes before using it (ns_handoff_p420_sig_ok).
 * WHY (plain): count how many times the VM fault handler was entered and which way it left.
 *
 * r24 CONVENTION (the H5 defect, VERIFIED from H5's 68K ring): the arena emulator's r24
 * is NOT the opcode address.  After `lhau r27,2(r24)` it points 2 bytes past the word
 * just fetched, so while an instruction at A of length L runs, r24 takes the settled
 * values A+2 .. A+L (one step per extension word; ring: movea.l $4(a2),a0 at 2cd17e ->
 * r24 2cd180, 2cd182).  A branch/jsr/rts additionally shows the TARGET T itself for a
 * moment (vector dispatch at 6806d7dc: r24=2d1538 before the prefetch), and T equals
 * the end A+L of whatever instruction precedes T.  The H4/H5 table matched [A, A+len),
 * so every "exit" label actually counted the instruction BEFORE it (H5: "+4462 decline"
 * = 82,060 was the always-executed bne.b; "+4468 rte" = 20 was the jmp's last ext word).
 * Rule now: an instruction at off/len is entered when r24-base-off is in [2, len) for a
 * multi-word instruction (its end is excluded because it is also a branch target's
 * transient), or == 2 for a one-word instruction.  Regions are chosen so that their
 * A+2 is never a branch target or return address (checked against the H5 image), e.g.
 * sel 3 is counted on the movea that loads the vector, not on `jsr (a0)`, whose A+2 is
 * the return address.
 * Does NOT establish: that a region "hit" means a branch was taken -- only that the 68k
 * PC was there; exits are chosen so that reaching them implies the branch outcome. */
struct NsP420Region { uint32_t off, len; const char *name; };
static const NsP420Region ns_p420_regions[] = {
	{ 0x4448u, 4u, "+4448 vector-2 entry (ori.w #$700,sr)" },
	{ 0x0008u, 8u, "+0008 fault path entry (link.w/movem)" },
	{ 0x04bcu, 4u, "+04bc frame decode entry (link.w)" },
	{ 0x0dc2u, 4u, "+0dc2 region lookup entry (link.w)" },
	{ 0x0054u, 2u, "+0054 moveq #0: lookup returned a node (past beq.w)" },
	{ 0x007au, 2u, "+007a move.w d6,d0: VMGlobals+0x4a nesting guard declined" },
	{ 0x008eu, 4u, "+008e movea.l 4(a2),a0: sel 3 VMIsResident about to be called" },
	{ 0x0122u, 2u, "+0122 move.w d6,d0: return d0=0 (lookup null or [a4+0x38]==0)" },
	{ 0x00cau, 2u, "+00ca moveq #1: return d0=1 after page-in (sel 3 said not resident)" },
	{ 0x011eu, 2u, "+011e moveq #1: return d0=1 (sel 3 said resident, +0x6c path)" },
	{ 0x4462u, 6u, "+4462 jmp ([$8]): decline to old vector 2" },
	{ 0x4468u, 2u, "+4468 rte: handled" },
};
static const unsigned NS_P420_REGIONS = sizeof(ns_p420_regions) / sizeof(ns_p420_regions[0]);

/* Region index of an arena r24 value for a verified payload base, or -1 (rule above).
 * base == 0 means unknown. */
static inline int ns_handoff_p420_region(uint32_t base, uint32_t r24)
{
	if (!base || r24 < base) return -1;
	const uint32_t off = r24 - base;
	for (unsigned i = 0; i < NS_P420_REGIONS; ++i) {
		const uint32_t a = ns_p420_regions[i].off, len = ns_p420_regions[i].len;
		if (off < a + 2u) continue;
		const uint32_t rel = off - a;
		if (len <= 2u ? rel == 2u : rel < len) return (int)i;
	}
	return -1;
}

/* The first 12 bytes of ptch 420 +0x4448 as read from the H3b image at 0x2d1538:
 * ori.w #$700,sr / movem.l d0-d2/a0-a1,-(a7) / pea $14(a7).  A vector-2 target that does
 * not start with these bytes is not ptch 420 and yields no base. */
static inline bool ns_handoff_p420_sig_ok(const uint8_t *p)
{
	static const uint8_t sig[12] = { 0x00,0x7c,0x07,0x00, 0x48,0xe7,0xe0,0xc0, 0x48,0x6f,0x00,0x14 };
	return memcmp(p, sig, sizeof sig) == 0;
}

/* Entry counter: counts a region once per ENTRY (previous r24 outside that region). */
struct NsP420Counter {
	uint32_t base, last_r24;
	uint64_t entries[16];
};
static inline void ns_handoff_p420_step(NsP420Counter *c, uint32_t r24)
{
	if (r24 == c->last_r24) return;
	const int now = ns_handoff_p420_region(c->base, r24);
	const int was = ns_handoff_p420_region(c->base, c->last_r24);
	if (now >= 0 && now != was) c->entries[now]++;
	c->last_r24 = r24;
}

/* Decode a 68k exception frame header and, for format $B, the fields ptch 420's +0x4bc
 * reads: SSW (+0xa) and data-cycle fault address (+0x10).  p must hold 0x14 bytes. */
struct NsFrameDecode { uint16_t sr, fmtvec, ssw; uint32_t pc, fa; unsigned format, vecoff; };
static inline NsFrameDecode ns_handoff_decode_frame(const uint8_t *p)
{
	NsFrameDecode d;
	d.sr = ns_handoff_be16(p); d.pc = ns_handoff_be32(p + 2); d.fmtvec = ns_handoff_be16(p + 6);
	d.format = d.fmtvec >> 12; d.vecoff = d.fmtvec & 0x0fff;
	d.ssw = d.format == 0xb ? ns_handoff_be16(p + 0xa) : 0;
	d.fa = d.format == 0xb ? ns_handoff_be32(p + 0x10) : 0;
	return d;
}

/* CB+0x5c LA_EmulatorKernelTrapTable (EmulatorPublic.a ContextBlock; live ECB holds
 * 6806e8c0 in H5).  Added after H5 (layer 4, 2026-09-16).  WHY (technical): the only
 * reader of [r31+0x15c] in the emulator's ROM range 0x50360000..0x50380000 is the tail of
 * the emulator's own $B-frame rte at ROM 0x5036d6f0 (`lwz r3,0x15c(r31); mtlr r3; ...;
 * li r3,0; blr`), which returns to the NK through the trap table (kcReturnFromException,
 * r3=0 -> resume at CB+0x84).  The NK's init writes this cell on the LIVE page; nothing
 * writes it on the forge page r31 points at.  WHY (plain): if the forge cell is 0, the
 * first rte from a handled bus error jumps to PPC address 0 instead of back into the
 * kernel, walks low memory, and traps on BufPtr's bytes at 0x10c -- the H5 loop.
 * Does NOT establish: that 0x5c is the only missing cell on the $B return path (the NK's
 * RFE also reads CB+0x8c LR, which nothing copies forge->live; equal in H5 by accident). */
static const uint32_t NS_HO_CB_TRAPTABLE_CELL = 0x5cu;

#endif /* NS_FAULT_HANDOFF_H */
