/*
 *  ns_illegal_opcode_census.h -- #2927: what reaches the generic illegal-opcode path, by
 *  opcode identity, with first/last PC and a count.  Pure state: no I/O, no allocation, no
 *  emulator dependency, so the accounting is unit-testable off-target
 *  (ns_illegal_opcode_census_test.cpp).
 *
 *  WHY (technical): `ignoreillegal` defaults true (prefs_items.cpp: added false in 2009,
 *  `efdfb01aa`; flipped to true without a stated reason in kanjitalk755/macemu 2022,
 *  `d4f885559`; its message moved after the skip in 2026, `834cdc02a`, to silence an illegal-
 *  instruction flood while booting Mac OS 7.5), so every word the decoder does not know
 *  retires as a silent no-op with no receipt.  That hid a wild-PC march through 84 MiB of
 *  zero words (I1151-VMOFF-SEGV-ANATOMY.md) and left "nothing else is swallowed" provable only
 *  by a branch-only census (FALSIFICATION-LEDGER 1151-SWALLOWED-OPCODES).  This table makes the
 *  generic path visible on every arm by default, so a later switch to fail-stop can rest on
 *  surveys rather than on one boot.
 *  WHY (plain): if the emulator skips an instruction it does not understand, say so.
 *
 *  Identity = primary<<10 | xo for the XO-bearing primaries (4, 19, 31, 59, 63), else
 *  primary<<10: the same key as the 1151 census, so its results compare row for row.  The table
 *  keeps the first NS_ILLEGAL_CENSUS_ROWS identities; later new identities are counted in
 *  `overflow_hits`, so a full table cannot hide a hit by omission.  It does NOT know why a word
 *  was undecoded (a wild PC, data executed as code, or a real instruction we lack): the PCs and
 *  the opcode word are the evidence for that, not the count.
 */

#ifndef NEWSHEEP_NS_ILLEGAL_OPCODE_CENSUS_H
#define NEWSHEEP_NS_ILLEGAL_OPCODE_CENSUS_H

#include <stdint.h>

enum { NS_ILLEGAL_CENSUS_ROWS = 32 };

struct NsIllegalCensusRow {
	uint32_t identity;
	uint32_t first_pc, first_opcode, last_pc;
	uint64_t hits;
};

struct NsIllegalCensus {
	struct NsIllegalCensusRow rows[NS_ILLEGAL_CENSUS_ROWS];
	uint32_t nrows;
	uint64_t total_hits;
	uint64_t overflow_hits;   /* hits of identities that found the table full */
};

static inline uint32_t ns_illegal_identity(uint32_t opcode)
{
	const uint32_t primary = opcode >> 26;
	const int has_xo = primary == 4 || primary == 19 || primary == 31 ||
	                   primary == 59 || primary == 63;
	return (primary << 10) | (has_xo ? ((opcode >> 1) & 0x3ffu) : 0u);
}

/* Returns the 1-based ordinal of this hit across all identities (total_hits after the note). */
static inline uint64_t ns_illegal_census_note(struct NsIllegalCensus *c, uint32_t pc, uint32_t opcode)
{
	const uint32_t id = ns_illegal_identity(opcode);
	c->total_hits++;
	for (uint32_t i = 0; i < c->nrows; i++) {
		if (c->rows[i].identity == id) {
			c->rows[i].hits++;
			c->rows[i].last_pc = pc;
			return c->total_hits;
		}
	}
	if (c->nrows < NS_ILLEGAL_CENSUS_ROWS) {
		struct NsIllegalCensusRow *r = &c->rows[c->nrows++];
		r->identity = id;
		r->first_pc = r->last_pc = pc;
		r->first_opcode = opcode;
		r->hits = 1;
	} else {
		c->overflow_hits++;
	}
	return c->total_hits;
}

#endif /* NEWSHEEP_NS_ILLEGAL_OPCODE_CENSUS_H */
