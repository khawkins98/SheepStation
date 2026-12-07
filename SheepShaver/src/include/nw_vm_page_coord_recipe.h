/*
 *  nw_vm_page_coord_recipe.h - family-pinned NanoKernel VM page-coordination windows
 *
 *  WHAT THIS IS (plain terms)
 *  --------------------------
 *  The admitted Trampoline expands its own live copy of the NanoKernel after
 *  static ROM patching.  Three small instruction windows inside that copy are
 *  the seams the host has to take over so a relocated RAM base and the shadow
 *  page publication work: the page-coordinate consumer, the page-array index
 *  read, and the selector-17 page-status call.  Those windows sit at DIFFERENT
 *  offsets in each NanoKernel version.  This module is the one place that says
 *  "for family X, the windows are at these offsets and must contain exactly
 *  these instruction words".
 *
 *  WHY IT IS ITS OWN PURE MODULE (technical terms)
 *  -----------------------------------------------
 *  The consumer (ns_m18_patch_vm_page_coord() in sheepshaver_glue.cpp) cannot
 *  be unit-tested: it needs a booted guest.  Keeping the recipe table pure and
 *  dependency-free means the family keying, the offsets, and every expected
 *  word ARE covered by an offline test, so a wrong or widened window is caught
 *  by `make -C SheepShaver/src/machine check-portable` rather than by a boot.
 *
 *  THE INVARIANT THIS PROTECTS
 *  ---------------------------
 *  Patching an instruction the NanoKernel did not actually place there
 *  overwrites live supervisor code with an EMUL_OP and corrupts the kernel
 *  silently -- the failure looks like an unrelated crash minutes later.  So the
 *  contract is fail-closed in BOTH directions:
 *    - an unknown family yields NO recipe (the caller must refuse and patch
 *      nothing: "a drifted family remains completely untouched"), and
 *    - a known family yields the complete preimage, every word of which the
 *      caller must compare before it writes anything.
 *
 *  BOUNDED LIMITS -- DO NOT WIDEN
 *  ------------------------------
 *  These are exhaustive, closed, per-family constants, NOT a pattern search and
 *  NOT a version range.  A later agent must NOT:
 *    - add a "nearest offset" / scan / heuristic fallback,
 *    - drop or wildcard any expected word to make a boot advance,
 *    - reuse one family's offsets for another family, or
 *    - map a new NanoKernel version onto an existing row.
 *  A NEW FAMILY REQUIRES ITS OWN MEASURED ROW: dump that ROM's decoded image
 *  (rom-inspect --dump), locate the three windows in it, prove each byte
 *  pattern occurs EXACTLY ONCE in the whole 4 MiB image, and add a row here
 *  with its derivation recorded.  Anything less is a forge.
 *
 *  HOW THE ROWS BELOW WERE DERIVED (2026-09-02, #1151)
 *  ---------------------------------------------------
 *  Both ROMs were decoded with `SheepShaver/rom-inspect/rom-inspect <rom>
 *  --dump <out>` and searched word-aligned for the three byte patterns:
 *    v02.27 ("2001-12-19 - Mac OS ROM 9.0.1.rom") -- site 0x00318a14,
 *      array 0x00318ac0, selector17 0x00318f60; each pattern occurs exactly
 *      once in the decoded image.  These reproduce the constants that were
 *      already in ns_m18_patch_vm_page_coord(), i.e. this method is validated
 *      against the previously shipped v02.27 window.
 *    v02.24 ("2001-07-30 - Mac OS ROM 8.4.rom") -- site 0x00317e00,
 *      array 0x00317eac, selector17 0x0031834c; each pattern likewise occurs
 *      exactly once.  The whole VM handler region is the same source at a
 *      different link address: the three windows are word-for-word IDENTICAL
 *      to v02.27 and shift by a uniform -0xc14, which was cross-checked
 *      independently against the anchors lwz r9,0x6ac(r1) (0x318a24 ->
 *      0x317e10), stw r9,0x6b0(r1) (0x318a48 -> 0x317e34), lwz r15,0x6b0(r1)
 *      and lwz r5,0x6a8(r1).  The offsets are decoded-image offsets; the
 *      caller adds TrampolineRomVirt() (0x00c00000 on the measured boot), so
 *      the v02.24 shadow-publish store lands at guest 0x00f17e34 -- the
 *      v02.24 twin of the semantic anchor 0x00f18a48 ("stw r9,0x6b0(r1)",
 *      store the shadow EA into the NK VM geometry cell [r1+0x6b0]).
 *  The word arrays are deliberately NOT shared between the two rows even
 *  though they currently compare equal: each row is an independent measurement
 *  of its own ROM, and a shared array would let one family's drift silently
 *  redefine the other's contract.
 */

#ifndef NW_VM_PAGE_COORD_RECIPE_H
#define NW_VM_PAGE_COORD_RECIPE_H

#include <stdint.h>
#include <stddef.h>

/* Window lengths are part of the contract: the caller compares exactly this
 * many words and no fewer.  They are fixed, not per-family. */
#define NW_VM_PAGE_COORD_SITE_WORDS        17u
#define NW_VM_PAGE_COORD_ARRAY_WORDS        5u
#define NW_VM_PAGE_COORD_SELECTOR17_WORDS   2u

/* Which admitted NanoKernel family a recipe is pinned to.  This is an explicit
 * enum rather than a family STRING on purpose: the caller derives it from the
 * sealed post-commit ROM-compat contract (RomCompatIsV0224/RomCompatIsV0227/RomCompatIsV0228),
 * which is minted only after the exact decoded-SHA-256 / container-MD5 identity
 * plan commits.  No header word, file name, or operator env var can name a
 * family here. */
enum NwVmPageCoordFamily {
	NW_VM_PAGE_COORD_FAMILY_NONE = 0,   /* unknown/undecided -> no recipe */
	NW_VM_PAGE_COORD_FAMILY_V0224,
	NW_VM_PAGE_COORD_FAMILY_V0227,
	NW_VM_PAGE_COORD_FAMILY_V0228
};

struct NwVmPageCoordRecipe {
	const char *family_name;            /* telemetry only, never authority */
	uint32_t site_decoded_offset;       /* consumer/lookup/shadow window base */
	uint32_t array_decoded_offset;      /* page-array index window base */
	uint32_t selector17_decoded_offset; /* selector-17 page-status window base */
	const uint32_t *site_words;         /* NW_VM_PAGE_COORD_SITE_WORDS */
	const uint32_t *array_words;        /* NW_VM_PAGE_COORD_ARRAY_WORDS */
	const uint32_t *selector17_words;   /* NW_VM_PAGE_COORD_SELECTOR17_WORDS */
};

/* v02.27 -- measured in the decoded 9.0.1 ROM; identical to the constants this
 * patch site shipped with before the table existed, so the v02.27 path stays
 * byte-for-byte as strict as it was. */
static const uint32_t kNwVmPageCoordSiteWordsV0227[NW_VM_PAGE_COORD_SITE_WORDS] = {
	0x38e403ffu, /* addi  r7,r4,0x3ff   */ 0x54e6b2beu, /* srwi  r6,r7,10     */
	0x54a8a33eu, /* srwi  r8,r5,12      */ 0x7d083214u, /* add   r8,r8,r6     */
	0x812106acu, /* lwz   r9,0x6ac(r1)  */ 0x7c084840u, /* cmplw r8,r9        */
	0x38600004u, /* li    r3,4          */ 0x41810200u, /* bgt   +0x200       */
	0x7c044840u, /* cmplw r4,r9         */ 0x38600005u, /* li    r3,5         */
	0x418001f4u, /* blt   +0x1f4        */ 0x54a7a33eu, /* srwi  r7,r5,12     */
	0x48001259u, /* bl    +0x1258       */ 0x912106b0u, /* stw   r9,0x6b0(r1) */
	0x7d2f4b78u, /* mr    r15,r9        */ 0x54a7a33eu, /* srwi  r7,r5,12     */
	0x7ce73214u  /* add   r7,r7,r6      */
};
static const uint32_t kNwVmPageCoordArrayWordsV0227[NW_VM_PAGE_COORD_ARRAY_WORDS] = {
	0x4082ffe8u, /* bne   -0x18         */ 0x81e106b0u, /* lwz   r15,0x6b0(r1) */
	0x54a7b2beu, /* srwi  r7,r5,10      */ 0x7def3a14u, /* add   r15,r15,r7    */
	0x80a106a8u  /* lwz   r5,0x6a8(r1)  */
};
static const uint32_t kNwVmPageCoordSelector17WordsV0227[NW_VM_PAGE_COORD_SELECTOR17_WORDS] = {
	0x40860004u, /* bne cr1,+4: target is the following instruction */
	0x48000a99u  /* bl <page-status validator>                      */
};

/* v02.24 -- independently measured in the decoded "Mac OS ROM 8.4" image (the
 * ROM the 9.2.1 boot medium actually carries).  Word-identical to v02.27
 * because it is the same NanoKernel source at a different link address; kept
 * as its own array so the two contracts cannot drift into each other. */
static const uint32_t kNwVmPageCoordSiteWordsV0224[NW_VM_PAGE_COORD_SITE_WORDS] = {
	0x38e403ffu, 0x54e6b2beu, 0x54a8a33eu, 0x7d083214u,
	0x812106acu, 0x7c084840u, 0x38600004u, 0x41810200u,
	0x7c044840u, 0x38600005u, 0x418001f4u, 0x54a7a33eu,
	0x48001259u, 0x912106b0u, 0x7d2f4b78u, 0x54a7a33eu,
	0x7ce73214u
};
static const uint32_t kNwVmPageCoordArrayWordsV0224[NW_VM_PAGE_COORD_ARRAY_WORDS] = {
	0x4082ffe8u, 0x81e106b0u, 0x54a7b2beu, 0x7def3a14u,
	0x80a106a8u
};
static const uint32_t kNwVmPageCoordSelector17WordsV0224[NW_VM_PAGE_COORD_SELECTOR17_WORDS] = {
	0x40860004u, 0x48000a99u
};

/* v02.28 -- independently decoded universal 9.2.2 container MD5
 * d69b40cf8fe0fa00c98c75dd41e888d4, decoded SHA-256
 * 7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7.
 * All three complete windows occur exactly once in the full 4 MiB image,
 * at 0x318a14/0x318ac0/0x318f60. They and the surrounding helper code are
 * byte-identical to v02.27, so the existing register/offset contract applies.
 * This explicit row permits the normal shadow-publication seam; it does not
 * establish Finder, application or general VM-on compatibility. Separate
 * arrays retain independent family ownership despite the equal bytes. */
static const uint32_t kNwVmPageCoordSiteWordsV0228[NW_VM_PAGE_COORD_SITE_WORDS] = {
	0x38e403ffu, 0x54e6b2beu, 0x54a8a33eu, 0x7d083214u,
	0x812106acu, 0x7c084840u, 0x38600004u, 0x41810200u,
	0x7c044840u, 0x38600005u, 0x418001f4u, 0x54a7a33eu,
	0x48001259u, 0x912106b0u, 0x7d2f4b78u, 0x54a7a33eu,
	0x7ce73214u
};
static const uint32_t kNwVmPageCoordArrayWordsV0228[NW_VM_PAGE_COORD_ARRAY_WORDS] = {
	0x4082ffe8u, 0x81e106b0u, 0x54a7b2beu, 0x7def3a14u,
	0x80a106a8u
};
static const uint32_t kNwVmPageCoordSelector17WordsV0228[NW_VM_PAGE_COORD_SELECTOR17_WORDS] = {
	0x40860004u, 0x48000a99u
};

/* Fill *out with the pinned recipe for `family`.  Returns false -- leaving
 * *out untouched -- for NW_VM_PAGE_COORD_FAMILY_NONE, for any value outside
 * the closed enum, and for a NULL out pointer.  A false return means PATCH
 * NOTHING; it must never be treated as "use the last known good recipe". */
static inline bool NwVmPageCoordRecipeFor(NwVmPageCoordFamily family,
                                          NwVmPageCoordRecipe *out)
{
	if (out == NULL)
		return false;
	switch (family) {
	case NW_VM_PAGE_COORD_FAMILY_V0224:
		out->family_name                = "v02.24";
		out->site_decoded_offset        = 0x00317e00u;
		out->array_decoded_offset       = 0x00317eacu;
		out->selector17_decoded_offset  = 0x0031834cu;
		out->site_words                 = kNwVmPageCoordSiteWordsV0224;
		out->array_words                = kNwVmPageCoordArrayWordsV0224;
		out->selector17_words           = kNwVmPageCoordSelector17WordsV0224;
		return true;
	case NW_VM_PAGE_COORD_FAMILY_V0227:
		out->family_name                = "v02.27";
		out->site_decoded_offset        = 0x00318a14u;
		out->array_decoded_offset       = 0x00318ac0u;
		out->selector17_decoded_offset  = 0x00318f60u;
		out->site_words                 = kNwVmPageCoordSiteWordsV0227;
		out->array_words                = kNwVmPageCoordArrayWordsV0227;
		out->selector17_words           = kNwVmPageCoordSelector17WordsV0227;
		return true;
	case NW_VM_PAGE_COORD_FAMILY_V0228:
		out->family_name                = "v02.28";
		out->site_decoded_offset        = 0x00318a14u;
		out->array_decoded_offset       = 0x00318ac0u;
		out->selector17_decoded_offset  = 0x00318f60u;
		out->site_words                 = kNwVmPageCoordSiteWordsV0228;
		out->array_words                = kNwVmPageCoordArrayWordsV0228;
		out->selector17_words           = kNwVmPageCoordSelector17WordsV0228;
		return true;
	case NW_VM_PAGE_COORD_FAMILY_NONE:
	default:
		return false;
	}
}

/* Name the family the caller ACTUALLY detected, for diagnostics only.
 *
 * Technical: the sealed ROM-compat contract exposes one boolean per admitted
 * manifest row (RomCompatIsV0213/V0224/V0227/V0228).  A refusal that prints
 * only the booleans of the families that HAVE a recipe tells the reader "not
 * those" and never "this is v02.28"; this maps the full committed boolean set
 * to a printable label so the refusal can say which family it saw.
 *
 * Plain terms: without it a reader greps a REFUSED line, learns two things
 * were false, and has no way to find out what was true -- which is exactly how
 * a v02.28 refusal reads as a harmless skip.
 *
 * DELIBERATE LIMITS.  This is TELEMETRY, exactly like the `family_name` field
 * above, and must NEVER become authority: it returns a string, takes no
 * NwVmPageCoordFamily, and nothing here selects or unlocks a recipe --
 * NwVmPageCoordRecipeFor() remains the only selector and knows exactly
 * v02.24, v02.27 and v02.28.  Labelling a family is NOT admitting it.  More than one
 * bit set is an impossible double-commit, so it is reported loudly rather than
 * resolved by priority, matching the caller's "ask for all of them" discipline. */
static inline const char *NwVmPageCoordFamilyLabel(bool v0213, bool v0224,
                                                   bool v0227, bool v0228)
{
	const unsigned n = (v0213 ? 1u : 0u) + (v0224 ? 1u : 0u) +
	                   (v0227 ? 1u : 0u) + (v0228 ? 1u : 0u);
	if (n > 1u)
		return "AMBIGUOUS";
	if (v0213)
		return "v02.13";
	if (v0224)
		return "v02.24";
	if (v0227)
		return "v02.27";
	if (v0228)
		return "v02.28";
	return "unrecognised";
}

/* The offsets the caller patches, expressed once so the consumer cannot invent
 * its own arithmetic.  All are relative to site_decoded_offset except the
 * array index, which is relative to array_decoded_offset.  Derived from the
 * disassembly above:
 *   +16 lwz r9,0x6ac(r1)      the page-coordinate consumer
 *   +44 srwi r7,r5,12         first page-number lookup
 *   +52 stw r9,0x6b0(r1)      SHADOW PUBLISH (store shadow EA into [r1+0x6b0])
 *   +60 srwi r7,r5,12         second page-number lookup
 *   array +8 srwi r7,r5,10    the page-array index
 * These are fixed for every family precisely because the windows are the same
 * instruction sequence; if a future family's sequence differs, it needs its own
 * row AND its own offsets, not a tweak to these. */
#define NW_VM_PAGE_COORD_CONSUMER_DELTA        16u
#define NW_VM_PAGE_COORD_LOOKUP_FIRST_DELTA    44u
#define NW_VM_PAGE_COORD_SHADOW_PUBLISH_DELTA  52u
#define NW_VM_PAGE_COORD_LOOKUP_SECOND_DELTA   60u
#define NW_VM_PAGE_COORD_ARRAY_INDEX_DELTA      8u

#endif /* NW_VM_PAGE_COORD_RECIPE_H */
