/*
 *  test_ns_lowmem_zero_canonical.cpp - #1858 NS_LOWMEM_ZERO_CANONICAL decision.
 *
 *  Fixture values are measured: SheepShaver runtime07 guest stores 50010000 to $0
 *  (ROMBase 0x50000000), the seam's reseed 0x00100000, and QEMU q1858-14's
 *  ffc10000 (ROMBase 0xFFC00000).  The Pinball fclose flag test is bit 0x80 of
 *  the halfword at $0; the last checks pin that the armed value sets it and
 *  both unarmed values clear it.
 */
#include "ns_lowmem_zero_canonical.h"

#include <stdio.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
	fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail = 1; } } while (0)

static const uint32_t kRomBase = 0x50000000u;
static const uint32_t kSsp = 0x00100000u;

static bool fclose_heap_path(uint32_t word0) { return ((word0 >> 16) & 0x80u) != 0; }

int main()
{
	/* Unarmed: always the historical reseed, whatever [$0] holds. */
	{
		bool latched = false;
		const uint32_t olds[] = { 0x7c3143a6u, kSsp, 0x50010000u, 0xffc10000u, 0u };
		for (uint32_t o : olds) {
			NsLowmemZeroAction a = NsLowmemZeroDecide(false, &latched, o, kRomBase, kSsp);
			CHECK(a.write && a.value == kSsp && !a.rewrote && a.reseed4);
		}
		CHECK(!latched);
	}
	/* Armed, before the ROM producer: reseed unchanged (the continuation may read $0). */
	{
		bool latched = false;
		NsLowmemZeroAction a = NsLowmemZeroDecide(true, &latched, 0x7c3143a6u, kRomBase, kSsp);
		CHECK(a.write && a.value == kSsp && a.reseed4 && !latched);
		a = NsLowmemZeroDecide(true, &latched, kSsp, kRomBase, kSsp);
		CHECK(a.write && a.value == kSsp && a.reseed4 && !latched);
		/* First sighting of ROMBase+0x10000: latch and store the canonical word. */
		a = NsLowmemZeroDecide(true, &latched, 0x50010000u, kRomBase, kSsp);
		CHECK(latched && a.write && a.rewrote && a.value == 0xffc10000u);
		/* ...and keeps the ROM's own [$4] from then on (armed A1: the reseeded
		 * ROMBase+0x2a sent free(fp->buf) into a ROM "block"). */
		CHECK(!a.reseed4);
		/* Post-latch: canonical value stays; no reseed. */
		a = NsLowmemZeroDecide(true, &latched, 0xffc10000u, kRomBase, kSsp);
		CHECK(!a.write && !a.reseed4);
		/* A later RAM copy of the producer rewrites it again. */
		a = NsLowmemZeroDecide(true, &latched, 0x50010000u, kRomBase, kSsp);
		CHECK(a.write && a.rewrote && a.value == 0xffc10000u);
		/* Any other guest value is left alone. */
		a = NsLowmemZeroDecide(true, &latched, 0x12345678u, kRomBase, kSsp);
		CHECK(!a.write && !a.reseed4);
	}
	/* A ROM already at the canonical base: nothing to rewrite. */
	{
		bool latched = false;
		NsLowmemZeroAction a = NsLowmemZeroDecide(true, &latched, 0xffc10000u, 0xffc00000u, kSsp);
		CHECK(latched && !a.write && !a.rewrote);
	}
	/* The consumer this exists for: Pinball's fclose(NULL) flag test. */
	CHECK(fclose_heap_path(NS_LOWMEM_CANONICAL_ROMBASE + NS_LOWMEM_ZERO_ROM_OFFSET));
	CHECK(!fclose_heap_path(kRomBase + NS_LOWMEM_ZERO_ROM_OFFSET));
	CHECK(!fclose_heap_path(kSsp));
	/* The heap path then calls free([$4]); free returns early when the size word
	 * at ptr-4 is odd.  ROM offset 0xFFFC (decoded v02.27/v02.28) is 0x65725043,
	 * read by hardware's free(0xFFC10000) and by our free(ROMBase+0x10000) alike;
	 * ROM offset 0x26 (behind the reseeded ROMBase+0x2a) is 0x4efa4618, even. */
	CHECK((0x65725043u & 1u) == 1u && (0x4efa4618u & 1u) == 0u);

	if (g_fail) {
		fprintf(stderr, "test_ns_lowmem_zero_canonical: FAIL\n");
		return 1;
	}
	printf("test_ns_lowmem_zero_canonical: PASS\n");
	return 0;
}
