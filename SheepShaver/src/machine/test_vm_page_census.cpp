/*
 *  test_vm_page_census.cpp - #1151: POSITIVE CONTROLS for the guest page-table census.
 *
 *  This suite exists because the census's whole value is in a ZERO being believable.  A
 *  zero from an instrument that cannot report a non-zero is worthless, so every counter
 *  that could carry the verdict is proven here to MOVE on a synthetic table that contains
 *  exactly the thing we are hunting:
 *      - a valid PTE in a populated HTAB,
 *      - a resident DIRECT FlatPageList row whose frame is not its logical page,
 *      - a resident InHTAB row whose PTE frame is not its logical page,
 *      - a non-resident row, backing-marked and not,
 *      - an InHTAB row whose index leaves the table (must FAIL CLOSED, never be read as
 *        an address - the 0x8000 stride trap).
 *  Then the negative: a purely linear map reports zero deviants.  Positive first, so the
 *  negative means something.
 */
#include "vm_page_census.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c, msg) do { if (!(c)) { fprintf(stderr, "  ! FAIL: %s\n", msg); g_fail = 1; } \
                           else        fprintf(stderr, "  ok: %s\n", msg); } while (0)

/* Synthetic guest physical memory: an HTAB and a FlatPageList array. */
#define HTABORG    0x00300000u
#define HTAB_BYTES 0x00010000u
#define FLATPTR    0x00400000u
#define FLATN      64u

static uint32_t g_htab[HTAB_BYTES / 4];
static uint32_t g_flat[FLATN];

static int mem_read(uint32_t pa, uint32_t *out, void *ctx)
{
	(void)ctx;
	if (pa >= HTABORG && pa + 4 <= HTABORG + HTAB_BYTES && !(pa & 3)) {
		*out = g_htab[(pa - HTABORG) / 4];
		return 0;
	}
	if (pa >= FLATPTR && pa + 4 <= FLATPTR + FLATN * 4 && !(pa & 3)) {
		*out = g_flat[(pa - FLATPTR) / 4];
		return 0;
	}
	return -1;                     /* unreadable: the census must count, not invent */
}

/* A reader that refuses everything - proves "unreadable" is reported, not silently zero. */
static int mem_deny(uint32_t pa, uint32_t *out, void *ctx)
{ (void)pa; (void)out; (void)ctx; return -1; }

static void put_pte(uint32_t index, uint32_t vsid, uint32_t frame, int valid)
{
	const uint32_t w = index * 2u;
	g_htab[w]     = (valid ? 0x80000000u : 0u) | ((vsid & 0xffffffu) << 7);
	g_htab[w + 1] = frame & 0xfffff000u;
}

int main(void)
{
	memset(g_htab, 0, sizeof g_htab);
	memset(g_flat, 0, sizeof g_flat);

	/* ---- decode unit: every arm of the kernel's own decode --------------- */
	{
		uint32_t f = 0xdeadbeef;
		CHECK(NsVmFlatPageDecode(0x00000000u, HTABORG, HTAB_BYTES, mem_read, 0, &f) == 0,
		      "decode: M68pdResident clear -> non-resident, no frame");
		f = 0;
		CHECK(NsVmFlatPageDecode(0x10004021u, HTABORG, HTAB_BYTES, mem_read, 0, &f) == 1 &&
		      f == 0x10004000u,
		      "decode: DIRECT row 0x10004021 -> frame 0x10004000 (0xfffff000 mask)");
		/* The banked positive control: 0x00000821 is InHTAB index 0; PTE 0 word1
		 * 0x10004112 must recover exactly the pre-move frame 0x10004000. */
		put_pte(0, 1, 0x10004000u, 1);
		g_htab[1] = 0x10004112u;                 /* low bits present: mask must drop them */
		f = 0;
		CHECK(NsVmFlatPageDecode(0x00000821u, HTABORG, HTAB_BYTES, mem_read, 0, &f) == 1 &&
		      f == 0x10004000u,
		      "decode: InHTAB row 0x821 -> PTE[0].w1 0x10004112 -> frame 0x10004000");
		/* The 0x8000-stride trap: an index past the table must FAIL CLOSED. */
		CHECK(NsVmFlatPageDecode(0xfffff821u, HTABORG, HTAB_BYTES, mem_read, 0, &f) == -1,
		      "decode: InHTAB index past the HTAB fails closed (never read as an address)");
		/* An InHTAB row pointing at a non-valid PTE must also fail closed. */
		put_pte(4, 0, 0x20000000u, 0);
		CHECK(NsVmFlatPageDecode((4u << 12) | 0x821u, HTABORG, HTAB_BYTES, mem_read, 0, &f) == -1,
		      "decode: InHTAB row over a non-valid PTE fails closed");
		CHECK(NsVmFlatPageDecode(0x00000821u, HTABORG, HTAB_BYTES, mem_deny, 0, &f) == -1,
		      "decode: unreadable PTE fails closed rather than reporting a frame");
	}

	/* ---- HTAB census: POSITIVE, then the empty negative ------------------ */
	{
		memset(g_htab, 0, sizeof g_htab);
		put_pte(0, 0x11, 0x10004000u, 1);
		put_pte(1, 0x11, 0x10005000u, 1);
		put_pte(2, 0x00, 0x10006000u, 1);         /* VSID 0 */
		g_htab[2 * 2] |= 0x00000040u;             /* H bit on PTE 2 */
		NsVmHtabCensus h;
		CHECK(NsVmHtabCensusRun(0x0030001fu, mem_read, 0, 0, &h) == 0,
		      "htab: SDR1 0x0030001f is walkable");
		CHECK(h.htaborg == HTABORG && h.htab_bytes == 0x00200000u,
		      "htab: HTABORG/size decoded from SDR1 (mask 0x1f -> 2MB)");
		/* Only the first 64KB is backed; the rest must be READ FAILURES, not zeros
		 * silently counted as "no PTE".  This is the instrument admitting blindness. */
		CHECK(h.read_failures > 0,
		      "htab: unreadable PTEGs are counted as read failures, not as clean zeros");
		CHECK(h.valid_ptes == 3, "htab: POSITIVE - three valid PTEs are seen");
		CHECK(h.valid_ptes_v0 == 1, "htab: VSID==0 PTEs split out");
		CHECK(h.secondary_ptes == 1, "htab: H-bit (secondary) PTEs split out");
		CHECK(h.distinct_frames_sampled == 3, "htab: three distinct frames");
		CHECK(h.min_frame == 0x10004000u && h.max_frame == 0x10006000u,
		      "htab: frame range reported");

		memset(g_htab, 0, sizeof g_htab);
		NsVmHtabCensus e;
		CHECK(NsVmHtabCensusRun(0x00300000u, mem_read, 0, 1024, &e) == 0 &&
		      e.valid_ptes == 0,
		      "htab: NEGATIVE - a zeroed table reports zero valid PTEs");
		CHECK(NsVmHtabCensusRun(0x00000000u, mem_read, 0, 0, &e) == -1,
		      "htab: SDR1 with no HTABORG is refused, not censused as empty");
	}

	/* ---- FlatPageList census: POSITIVE ----------------------------------- */
	{
		memset(g_htab, 0, sizeof g_htab);
		memset(g_flat, 0, sizeof g_flat);
		/* A linear map with base 0x10000000: row i -> frame 0x10000000 + (i<<12). */
		for (uint32_t i = 0; i < FLATN; i++)
			g_flat[i] = (0x10000000u + (i << 12)) | 0x21u;   /* resident + CacheNotIO */
		/* Now plant exactly what we are hunting:
		 *   row 5  - DIRECT, frame off the linear map by one page   -> (a)
		 *   row 6  - InHTAB, PTE frame off the linear map           -> (b)
		 *   row 7  - non-resident, backing-marked                   -> (c)
		 *   row 8  - non-resident, not backing-marked               -> (c)
		 *   row 9  - InHTAB whose index leaves the table            -> fail closed
		 *   row 10 - InHTAB over a non-valid PTE                    -> fail closed
		 *   row 11 - InHTAB ON the linear map (must NOT count as deviant) */
		g_flat[5]  = 0x20000000u | 0x21u;
		put_pte(6, 0x11, 0x30000000u, 1);
		g_flat[6]  = (6u << 12) | 0x821u;
		g_flat[7]  = 0x00010000u;                 /* M68pdInited, resident clear */
		g_flat[8]  = 0x00000000u;
		g_flat[9]  = 0xfffff821u;
		put_pte(10, 0, 0x40000000u, 0);
		g_flat[10] = (10u << 12) | 0x821u;
		put_pte(11, 0x11, 0x10000000u + (11u << 12), 1);
		g_flat[11] = (11u << 12) | 0x821u;

		NsVmFlatPageCensus c;
		CHECK(NsVmFlatPageCensusRun(FLATPTR, FLATN, HTABORG, HTAB_BYTES, 0x10000000u,
		                            mem_read, 0, &c) == 0,
		      "flat: census runs");
		CHECK(c.nonresident == 2 && c.nonresident_inited == 1,
		      "flat: POSITIVE (c) - two non-resident rows, one backing-marked");
		CHECK(c.resident == FLATN - 2, "flat: resident count is the complement");
		CHECK(c.inhtab == 4, "flat: four InHTAB rows");
		CHECK(c.direct == FLATN - 6, "flat: the rest are DIRECT rows");
		CHECK(c.inhtab_bad_index == 1,
		      "flat: POSITIVE - an out-of-table InHTAB index is reported, not decoded");
		CHECK(c.inhtab_invalid_pte == 1,
		      "flat: POSITIVE - an InHTAB row over a non-valid PTE is reported");
		CHECK(c.modal_delta == 0x10000000u,
		      "flat: modal delta recovers the map's base WITHOUT it being assumed");
		CHECK(c.nonidentity_modal == 2,
		      "flat: POSITIVE (a)+(b) - exactly the two planted deviants are found");
		CHECK(c.nonidentity_direct_modal == 1,
		      "flat: POSITIVE (a) - the DIRECT deviant is attributed to DIRECT");
		CHECK(c.nonidentity_inhtab_modal == 1,
		      "flat: POSITIVE (b) - the InHTAB deviant is attributed to InHTAB");
		CHECK(c.sample_count == 2 && c.sample_index[0] == 5 &&
		      c.sample_frame[0] == 0x20000000u && c.sample_index[1] == 6 &&
		      c.sample_frame[1] == 0x30000000u,
		      "flat: deviant rows are reported verbatim for hand-checking");
		CHECK(c.nonidentity_rambase == 2,
		      "flat: the fixed ram_base cross-read agrees with the modal read here");
		CHECK(c.nonidentity_base0 == c.decoded,
		      "flat: the base-0 cross-read shows the base convention actually matters");
	}

	/* ---- FlatPageList census: the NEGATIVE that the verdict rests on ----- */
	{
		memset(g_flat, 0, sizeof g_flat);
		for (uint32_t i = 0; i < FLATN; i++)
			g_flat[i] = (0x10000000u + (i << 12)) | 0x21u;
		NsVmFlatPageCensus c;
		CHECK(NsVmFlatPageCensusRun(FLATPTR, FLATN, HTABORG, HTAB_BYTES, 0x10000000u,
		                            mem_read, 0, &c) == 0 &&
		      c.nonidentity_modal == 0 && c.nonresident == 0 &&
		      c.decoded == FLATN && c.modal_delta_count == FLATN,
		      "flat: NEGATIVE - a purely linear resident map reports zero of (a)(b)(c)");
		CHECK(NsVmFlatPageCensusRun(0, FLATN, HTABORG, HTAB_BYTES, 0, mem_read, 0, &c) == -1 &&
		      NsVmFlatPageCensusRun(FLATPTR, 0, HTABORG, HTAB_BYTES, 0, mem_read, 0, &c) == -1,
		      "flat: an absent pointer or zero count is refused, not censused as clean");
		CHECK(NsVmFlatPageCensusRun(FLATPTR, FLATN, HTABORG, HTAB_BYTES, 0,
		                            mem_deny, 0, &c) == 0 && c.read_failures == FLATN,
		      "flat: a fully unreadable array reports read failures, not a clean zero");
	}

	printf("test_vm_page_census: %s\n", g_fail ? "FAIL" : "ALL PASS");
	return g_fail;
}
