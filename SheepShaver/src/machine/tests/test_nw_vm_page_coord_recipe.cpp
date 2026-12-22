/* Offline gate for the family-pinned NanoKernel VM page-coordination windows
 * (#1151).  The production consumer (ns_m18_patch_vm_page_coord()) needs a
 * booted guest, so everything that CAN be proved offline is proved here: that
 * each admitted family selects its own measured row, that distinct windows are not
 * interchangeable, and that the caller's compare-before-write discipline
 * refuses a single wrong word on every measured family.
 *
 * The simulate_* helpers below mirror the production comparison loop exactly.
 * They are the test's model of the caller; if the caller's loop ever stops
 * checking every word, this file is where that must be caught. */

#include "nw_vm_page_coord_recipe.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int n_pass;
#define CHECK(c) do { assert(c); n_pass++; } while (0)

/* A stand-in for the copied NanoKernel: a flat big-endian image indexed by the
 * same decoded offsets the recipe carries. */
static const size_t kImageSize = 0x00320000u;

static void image_write32(unsigned char *img, uint32_t off, uint32_t v)
{
	img[off + 0] = (unsigned char)(v >> 24);
	img[off + 1] = (unsigned char)(v >> 16);
	img[off + 2] = (unsigned char)(v >> 8);
	img[off + 3] = (unsigned char)v;
}

static uint32_t image_read32(const unsigned char *img, uint32_t off)
{
	return ((uint32_t)img[off] << 24) | ((uint32_t)img[off + 1] << 16) |
	       ((uint32_t)img[off + 2] << 8) | (uint32_t)img[off + 3];
}

/* Lay down exactly the three windows this recipe expects, leaving everything
 * else as foreign filler -- the shape of a genuine image of that family. */
static void image_plant(unsigned char *img, const NwVmPageCoordRecipe *r)
{
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_SITE_WORDS; ++i)
		image_write32(img, r->site_decoded_offset + i * 4u, r->site_words[i]);
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_ARRAY_WORDS; ++i)
		image_write32(img, r->array_decoded_offset + i * 4u, r->array_words[i]);
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_SELECTOR17_WORDS; ++i)
		image_write32(img, r->selector17_decoded_offset + i * 4u,
		              r->selector17_words[i]);
}

/* The production decision, modelled: true only when ALL three windows match
 * word for word. */
static bool simulate_windows_match(const unsigned char *img,
                                   const NwVmPageCoordRecipe *r)
{
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_SITE_WORDS; ++i)
		if (image_read32(img, r->site_decoded_offset + i * 4u) != r->site_words[i])
			return false;
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_ARRAY_WORDS; ++i)
		if (image_read32(img, r->array_decoded_offset + i * 4u) != r->array_words[i])
			return false;
	for (unsigned i = 0; i < NW_VM_PAGE_COORD_SELECTOR17_WORDS; ++i)
		if (image_read32(img, r->selector17_decoded_offset + i * 4u) !=
		    r->selector17_words[i])
			return false;
	return true;
}

int main()
{
	NwVmPageCoordRecipe v24, v27, v28, scratch;

	/* --- selection ------------------------------------------------------ */
	CHECK(NwVmPageCoordRecipeFor(NW_VM_PAGE_COORD_FAMILY_V0227, &v27));
	CHECK(strcmp(v27.family_name, "v02.27") == 0);
	CHECK(NwVmPageCoordRecipeFor(NW_VM_PAGE_COORD_FAMILY_V0224, &v24));
	CHECK(strcmp(v24.family_name, "v02.24") == 0);

	/* An unknown family yields NOTHING.  This is the "drifted family remains
	 * completely untouched" rule: no fallback, no last-known-good row. */
	CHECK(!NwVmPageCoordRecipeFor(NW_VM_PAGE_COORD_FAMILY_NONE, &scratch));
	CHECK(!NwVmPageCoordRecipeFor((NwVmPageCoordFamily)99, &scratch));
	CHECK(!NwVmPageCoordRecipeFor(NW_VM_PAGE_COORD_FAMILY_V0227, NULL));

	/* --- the refusal must NAME the family it saw (#1300) ------------------ */
	/* The production refusal used to print only the two families that HAVE a
	 * recipe, so a v02.28 boot learned "not those two" and never "this is
	 * v02.28"; a reader took that for an informational skip and lost a morning
	 * on 2026-09-11.  The label below is what makes the line self-describing.
	 * It is TELEMETRY: every assertion here is about the STRING, and the
	 * recipe checks below remain independent of the printable label. */
	CHECK(strcmp(NwVmPageCoordFamilyLabel(false, false, false, true),
	             "v02.28") == 0);
	CHECK(strcmp(NwVmPageCoordFamilyLabel(false, false, false, true),
	             "unrecognised") != 0);
	CHECK(strcmp(NwVmPageCoordFamilyLabel(true, false, false, false),
	             "v02.13") == 0);
	CHECK(strcmp(NwVmPageCoordFamilyLabel(false, true, false, false),
	             "v02.24") == 0);
	CHECK(strcmp(NwVmPageCoordFamilyLabel(false, false, true, false),
	             "v02.27") == 0);
	/* Nothing committed at all -- the label must not borrow a neighbour. */
	CHECK(strcmp(NwVmPageCoordFamilyLabel(false, false, false, false),
	             "unrecognised") == 0);
	/* An impossible double-commit stays loud instead of being resolved by
	 * priority, matching the caller's "ask for all of them" discipline. */
	CHECK(strcmp(NwVmPageCoordFamilyLabel(true, true, false, false),
	             "AMBIGUOUS") == 0);
	CHECK(strcmp(NwVmPageCoordFamilyLabel(false, true, false, true),
	             "AMBIGUOUS") == 0);
	CHECK(strcmp(NwVmPageCoordFamilyLabel(false, false, true, true),
	             "AMBIGUOUS") == 0);
	CHECK(strcmp(NwVmPageCoordFamilyLabel(true, true, true, true),
	             "AMBIGUOUS") == 0);
	/* The label never returns NULL, so the caller's %s can never be undefined
	 * behaviour on the very path a reader is relying on. */
	CHECK(NwVmPageCoordFamilyLabel(false, false, false, false) != NULL);

	/* v02.28 is now independently measured, rather than admitted by its
	 * diagnostic label. Unsupported enum values still cannot borrow a row. */
	CHECK(NwVmPageCoordRecipeFor(NW_VM_PAGE_COORD_FAMILY_V0228, &v28));
	CHECK(strcmp(v28.family_name, "v02.28") == 0);
	CHECK(v28.site_decoded_offset == 0x00318a14u);
	CHECK(v28.array_decoded_offset == 0x00318ac0u);
	CHECK(v28.selector17_decoded_offset == 0x00318f60u);
	CHECK(v28.site_words != v27.site_words);
	CHECK(v28.array_words != v27.array_words);
	CHECK(v28.selector17_words != v27.selector17_words);
	CHECK(memcmp(v28.site_words, v27.site_words,
	             NW_VM_PAGE_COORD_SITE_WORDS * sizeof(uint32_t)) == 0);
	CHECK(memcmp(v28.array_words, v27.array_words,
	             NW_VM_PAGE_COORD_ARRAY_WORDS * sizeof(uint32_t)) == 0);
	CHECK(memcmp(v28.selector17_words, v27.selector17_words,
	             NW_VM_PAGE_COORD_SELECTOR17_WORDS * sizeof(uint32_t)) == 0);
	CHECK(!NwVmPageCoordRecipeFor((NwVmPageCoordFamily)4, &scratch));

	/* --- the measured constants ----------------------------------------- */
	/* v02.27: the offsets this patch site shipped with before the table
	 * existed.  Restating them here is the regression lock on "do not loosen
	 * or move the v02.27 path". */
	CHECK(v27.site_decoded_offset       == 0x00318a14u);
	CHECK(v27.array_decoded_offset      == 0x00318ac0u);
	CHECK(v27.selector17_decoded_offset == 0x00318f60u);
	CHECK(v27.site_words[0]  == 0x38e403ffu);   /* addi r7,r4,0x3ff       */
	CHECK(v27.site_words[4]  == 0x812106acu);   /* lwz  r9,0x6ac(r1)      */
	CHECK(v27.site_words[13] == 0x912106b0u);   /* stw  r9,0x6b0(r1)      */
	CHECK(v27.site_words[16] == 0x7ce73214u);   /* add  r7,r7,r6          */
	CHECK(v27.array_words[0] == 0x4082ffe8u);
	CHECK(v27.array_words[4] == 0x80a106a8u);   /* lwz  r5,0x6a8(r1)      */
	CHECK(v27.selector17_words[0] == 0x40860004u);
	CHECK(v27.selector17_words[1] == 0x48000a99u);

	/* v02.24: measured in the decoded "Mac OS ROM 8.4" image; the same
	 * NanoKernel source at a link address 0xc14 lower. */
	CHECK(v24.site_decoded_offset       == 0x00317e00u);
	CHECK(v24.array_decoded_offset      == 0x00317eacu);
	CHECK(v24.selector17_decoded_offset == 0x0031834cu);
	CHECK(v27.site_decoded_offset       - v24.site_decoded_offset       == 0xc14u);
	CHECK(v27.array_decoded_offset      - v24.array_decoded_offset      == 0xc14u);
	CHECK(v27.selector17_decoded_offset - v24.selector17_decoded_offset == 0xc14u);

	/* The two rows must be genuinely distinct sites -- if they ever compare
	 * equal, the table has stopped being family-keyed and one family is
	 * silently patching the other's addresses. */
	CHECK(v24.site_decoded_offset       != v27.site_decoded_offset);
	CHECK(v24.array_decoded_offset      != v27.array_decoded_offset);
	CHECK(v24.selector17_decoded_offset != v27.selector17_decoded_offset);
	/* ...while carrying independently measured, equal instruction words. */
	CHECK(v24.site_words != v27.site_words);    /* separate storage, not shared */
	CHECK(memcmp(v24.site_words, v27.site_words,
	             NW_VM_PAGE_COORD_SITE_WORDS * sizeof(uint32_t)) == 0);
	CHECK(memcmp(v24.array_words, v27.array_words,
	             NW_VM_PAGE_COORD_ARRAY_WORDS * sizeof(uint32_t)) == 0);
	CHECK(memcmp(v24.selector17_words, v27.selector17_words,
	             NW_VM_PAGE_COORD_SELECTOR17_WORDS * sizeof(uint32_t)) == 0);

	/* --- patch-target arithmetic ---------------------------------------- */
	/* The shadow publication lands on the stw r9,0x6b0(r1) that stores the
	 * shadow EA into the NK VM geometry cell -- the semantic anchor, checked
	 * against the window words rather than restated as a literal. */
	CHECK(v27.site_words[NW_VM_PAGE_COORD_SHADOW_PUBLISH_DELTA / 4] == 0x912106b0u);
	CHECK(v24.site_words[NW_VM_PAGE_COORD_SHADOW_PUBLISH_DELTA / 4] == 0x912106b0u);
	CHECK(v27.site_words[NW_VM_PAGE_COORD_CONSUMER_DELTA / 4] == 0x812106acu);
	CHECK(v24.site_words[NW_VM_PAGE_COORD_CONSUMER_DELTA / 4] == 0x812106acu);
	CHECK(v27.site_words[NW_VM_PAGE_COORD_LOOKUP_FIRST_DELTA / 4] == 0x54a7a33eu);
	CHECK(v27.site_words[NW_VM_PAGE_COORD_LOOKUP_SECOND_DELTA / 4] == 0x54a7a33eu);
	CHECK(v27.array_words[NW_VM_PAGE_COORD_ARRAY_INDEX_DELTA / 4] == 0x54a7b2beu);
	CHECK(v24.array_words[NW_VM_PAGE_COORD_ARRAY_INDEX_DELTA / 4] == 0x54a7b2beu);
	/* Absolute guest addresses on the measured boot (rom_virt 0x00c00000). */
	CHECK(0x00c00000u + v27.site_decoded_offset +
	      NW_VM_PAGE_COORD_SHADOW_PUBLISH_DELTA == 0x00f18a48u);
	CHECK(0x00c00000u + v24.site_decoded_offset +
	      NW_VM_PAGE_COORD_SHADOW_PUBLISH_DELTA == 0x00f17e34u);

	/* --- the caller's compare-before-write discipline -------------------- */
	unsigned char *img = (unsigned char *)malloc(kImageSize);
	CHECK(img != NULL);

	for (int arm = 0; arm < 3; ++arm) {
		const NwVmPageCoordRecipe *own   = arm == 0 ? &v24 : (arm == 1 ? &v27 : &v28);
		const NwVmPageCoordRecipe *other = arm == 0 ? &v27 : &v24;

		/* A genuine image of this family matches its own recipe. */
		memset(img, 0xa5, kImageSize);
		image_plant(img, own);
		CHECK(simulate_windows_match(img, own));

		/* ...and does NOT match the other family's.  This is the exact bug
		 * being fixed: a v02.24 boot read v02.27's offsets and refused. */
		CHECK(!simulate_windows_match(img, other));

		/* One wrong word anywhere in any window refuses -- swept over every
		 * word of all three windows so no position is left unchecked. */
		for (unsigned i = 0; i < NW_VM_PAGE_COORD_SITE_WORDS; ++i) {
			const uint32_t off = own->site_decoded_offset + i * 4u;
			const uint32_t keep = image_read32(img, off);
			image_write32(img, off, keep ^ 1u);
			CHECK(!simulate_windows_match(img, own));
			image_write32(img, off, keep);
		}
		for (unsigned i = 0; i < NW_VM_PAGE_COORD_ARRAY_WORDS; ++i) {
			const uint32_t off = own->array_decoded_offset + i * 4u;
			const uint32_t keep = image_read32(img, off);
			image_write32(img, off, keep ^ 1u);
			CHECK(!simulate_windows_match(img, own));
			image_write32(img, off, keep);
		}
		for (unsigned i = 0; i < NW_VM_PAGE_COORD_SELECTOR17_WORDS; ++i) {
			const uint32_t off = own->selector17_decoded_offset + i * 4u;
			const uint32_t keep = image_read32(img, off);
			image_write32(img, off, keep ^ 1u);
			CHECK(!simulate_windows_match(img, own));
			image_write32(img, off, keep);
		}
		/* Restored image matches again -- proves the sweep above was testing a
		 * live comparison, not a permanently broken one. */
		CHECK(simulate_windows_match(img, own));
	}

	/* An image carrying NEITHER family's windows matches nothing. */
	memset(img, 0x00, kImageSize);
	CHECK(!simulate_windows_match(img, &v24));
	CHECK(!simulate_windows_match(img, &v27));
	CHECK(!simulate_windows_match(img, &v28));

	free(img);
	printf("test_nw_vm_page_coord_recipe: %d checks passed\n", n_pass);
	return 0;
}
