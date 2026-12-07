// #3008: block_cache::clear_range drops exactly the blocks whose words overlap the range.
//
// A unit test of the real block_cache<powerpc_block_info, lazy_allocator> (the decode
// cache's index) and powerpc_block_info::intersect, without a CPU.  Blocks are inserted the
// way the decoder inserts them (pc, end_pc = last word, add_to_cl_list, add_to_active_list).
// It covers what the guest fixture (run-decode-cache-span.py) cannot place: a window that
// wraps the hash table, an unaligned host range (FlushCodeCache(match, match + 2)), a
// page-sized range (the XLATE alias pages), aliases 128 KiB apart sharing buckets, an empty
// range, and the work bound per call.  What it does not establish: anything about the
// executor, the decoder's length cap (the guest fixture's longer-than-max case), or the JIT.
// #3010 review follow-ups (tests only): the probe window's wrap past the last bucket to bucket
// 0 now has blocks in the low buckets; the full-list walk is checked on its newest entry (the
// list head); and a block whose last word lies past 0xFFFFFFFC is pinned as a known oddity.
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int32_t int32;
typedef int64_t int64;
typedef uintptr_t uintptr;
#define PPC_DECODE_CACHE 1
#include "cpu/ppc/ppc-blockinfo.hpp"
#include "cpu/block-cache.hpp"

// Production (ppc-cpu.cpp) returns at once for a predecoded block (di != NULL); every block
// here is one, and without DYNGEN_DIRECT_BLOCK_CHAINING there is nothing else to do.
void powerpc_block_info::invalidate() {}

typedef block_cache<powerpc_block_info, lazy_allocator> cache_t;
static const uint32 MAXB = powerpc_block_info::DECODE_MAX_BYTES;
static uint64 dummy_di[4];   // storage only: a non-NULL di marks a predecoded block
static int failures = 0;

static void add(cache_t &c, uint32 pc, uint32 words)
{
	powerpc_block_info *bi = c.new_blockinfo();
	bi->init(pc);
	bi->di = (powerpc_block_info::decode_info *)dummy_di;   // invalidate() is a no-op for it
	bi->end_pc = pc + 4 * (words - 1);
	bi->min_pc = bi->end_pc;        // what the decoder stores (ppc-blockinfo.hpp), so the
	bi->max_pc = 0x50310000u;       // test also reads true on a tree that still uses them
	bi->size = words;
	c.add_to_cl_list(bi);
	c.add_to_active_list(bi);
}

static void expect(bool ok, const char *what, uint32 a = 0, uint32 b = 0)
{
	if (!ok) {
		++failures;
		printf("DCACHE-SPAN-UNIT FAIL %s %08x %08x\n", what, a, b);
	}
}

static bool present(cache_t &c, uint32 pc) { return c.find(pc) != NULL; }

int main()
{
	{   // A window that wraps the hash table: bucket of start = HASH_SIZE - 2.
		cache_t c;
		const uint32 line = (0x7ffeu << 2) | 0x10000000u;   // (line >> 2) & 0x7fff == 0x7ffe
		add(c, line - 64, 17);          // starts 64 B before, ends at line + 0
		add(c, line + 4, 2);            // starts inside, bucket 0x7fff (the last one)
		add(c, line + 8, 2);            // starts inside, bucket 0x0000: reached only by the wrap
		add(c, line + 28, 1);           // the line's last word, bucket 0x0005 (the last probed)
		add(c, line + 32, 1);           // first word after the line, bucket 0x0006: no overlap
		add(c, line - 128, 8);          // ends at line - 100: no overlap
		c.clear_range(line, line + 32);
		expect(!present(c, line - 64), "wrap: block ending in the line kept", line - 64);
		expect(!present(c, line + 4), "wrap: block inside the line kept", line + 4);
		// A walk that stops at the last bucket instead of wrapping to 0 keeps these two
		// (#3010 review: the R2 "no wrap" mutant survived with only the blocks above).
		expect(!present(c, line + 8), "wrap: block in bucket 0 kept (no wrap)", line + 8);
		expect(!present(c, line + 28), "wrap: block in bucket 5 kept (no wrap)", line + 28);
		expect(present(c, line + 32), "wrap: block after the line dropped", line + 32);
		expect(present(c, line - 128), "wrap: non-overlapping block dropped", line - 128);
	}
	{   // Unaligned host range of two bytes, as FlushCodeCache(match, match + 2) passes it.
		cache_t c;
		const uint32 x = 0x00402000u;
		add(c, x - 8, 3);               // last word at x
		add(c, x + 4, 2);
		c.clear_range(x + 2, x + 4);
		expect(!present(c, x - 8), "unaligned: block covering the halfword kept", x - 8);
		expect(present(c, x + 4), "unaligned: next block dropped", x + 4);
	}
	{   // A page range (the XLATE alias pages): blocks of the maximum length at both edges.
		cache_t c;
		const uint32 P = 0x00f13000u;
		add(c, P - (MAXB - 4), MAXB / 4);       // maximum length, last word = P
		add(c, P - MAXB, MAXB / 4);             // maximum length, last word = P - 4
		add(c, P + 4092, 3);                    // first word = the page's last word
		add(c, P + 4096, 2);                    // first word after the page
		add(c, P + 0x20000 + 16, 2);            // 128 KiB alias: same buckets, no overlap
		const uint32 work = c.clear_range(P, P + 4096);
		expect(!present(c, P - (MAXB - 4)), "page: max-length block ending at P kept");
		expect(present(c, P - MAXB), "page: block ending at P-4 dropped");
		expect(!present(c, P + 4092), "page: block starting on the last word kept");
		expect(present(c, P + 4096), "page: block after the page dropped");
		expect(present(c, P + 0x20000 + 16), "page: 128 KiB alias dropped");
		// 1024 + DECODE_MAX_INSNS - 1 buckets, plus the five blocks at most.
		expect(work <= 4096 / 4 + MAXB / 4 - 1 + 5, "page: work above the bound", work);
	}
	{   // One 32-byte line: work = DECODE_MAX_INSNS + 7 buckets + blocks found there.
		cache_t c;
		const uint32 L = 0x10004c00u;
		add(c, L - 16, 6);
		const uint32 work = c.clear_range(L, L + 32);
		expect(!present(c, L - 16), "line: block ending in the line kept");
		expect(work == 32 / 4 + MAXB / 4 - 1 + 1, "line: work is not the stated bound", work);
	}
	{   // At least HASH_SIZE words: one walk of the active list, every overlap dropped.
		cache_t c;
		const uint32 S = 0x00100000u;
		for (uint32 k = 0; k < 64; ++k)
			add(c, S + k * 0x1000u, 4);
		add(c, S - 0x40000u, 4);                // outside, below
		add(c, S + 0x20020u, 2);                // first word exactly at the range end
		const uint32 work = c.clear_range(S + 8, S + 0x20000u + 0x20);   // > 128 KiB
		for (uint32 k = 1; k < 32; ++k)
			expect(!present(c, S + k * 0x1000u), "large: block inside the range kept",
			       S + k * 0x1000u);
		expect(!present(c, S), "large: block straddling the start kept", S);
		expect(present(c, S + 0x21000u), "large: block after the range dropped");
		expect(present(c, S - 0x40000u), "large: block below the range dropped");
		// The bucket window never reaches a block starting at `end`; this full walk does, so
		// only here does intersect's own start bound (pc < end) decide.
		expect(present(c, S + 0x20020u), "large: block starting at the range end dropped");
		expect(work == 66, "large: not one walk of the 66 active blocks", work);
	}
	{   // Full-list walk, judged on its NEWEST entry: add_to_active_list puts the last block
		// added at the head, so a walk that skips the head keeps it.  #3010 review: the R1
		// "skip the active head" mutant was killed only through the work count; this pins the
		// block itself, both ways (a newest block that overlaps, then one that does not).
		cache_t c;
		const uint32 S = 0x00300000u;
		add(c, S + 0x40000u, 4);                // outside, above (oldest)
		add(c, S + 0x8000u, 4);                 // inside
		add(c, S + 0x10000u, 4);                // inside, NEWEST: the active head
		const uint32 work = c.clear_range(S, S + 0x20000u);   // 32,768 words: the full walk
		expect(work == 3, "newest: not one walk of the 3 active blocks", work);
		expect(!present(c, S + 0x10000u), "newest: overlapping head of the active list kept");
		expect(!present(c, S + 0x8000u), "newest: overlapping block kept");
		expect(present(c, S + 0x40000u), "newest: block above the range dropped");
		cache_t d;
		add(d, S + 0x8000u, 4);                 // inside
		add(d, S - 0x1000u, 4);                 // outside, NEWEST: the head must survive
		d.clear_range(S, S + 0x20000u);
		expect(present(d, S - 0x1000u), "newest: non-overlapping head of the active list dropped");
		expect(!present(d, S + 0x8000u), "newest: overlapping block behind the head kept");
	}
	{   // KNOWN ODDITY (pre-existing, #3010 review), pinned as today's behaviour, not endorsed:
		// the decoder keeps the PC in a uint32 (ppc-cpu.cpp dpc), so a block whose words run
		// past 0xFFFFFFFC gets end_pc wrapped to a small value, and intersect() (start <
		// end_pc + 4) is then false for any range at the block's head.  A range over its
		// wrapped tail is not probed either (the window looks only below its start, and the
		// block's bucket is 0x7ffe).  So such a block is never dropped by clear_range.  Guest
		// code at 0xFFFFFFF0.. is not a path this emulator runs (no ROM or RAM there), which is
		// why it is pinned, not fixed here.  If a fix makes these drop, flip both expectations
		// and delete this note: a silent change in either direction is what this catches.
		cache_t c;
		add(c, 0xFFFFFFF8u, 4);                 // words 0xFFFFFFF8, 0xFFFFFFFC, 0x0, 0x4
		const powerpc_block_info *bi = c.find(0xFFFFFFF8u);
		expect(bi && bi->end_pc == 0x4u, "oddity: end_pc did not wrap as the decoder wraps it",
		       bi ? (uint32)bi->end_pc : 0);
		c.clear_range(0xFFFFFFF8u, 0xFFFFFFFCu);
		expect(present(c, 0xFFFFFFF8u), "oddity: wrapped block now dropped by a head range "
		       "(fixed? flip this expectation)");
		c.clear_range(0x0u, 0x8u);
		expect(present(c, 0xFFFFFFF8u), "oddity: wrapped block now dropped by a tail range "
		       "(fixed? flip this expectation)");
	}
	{   // Empty and inverted ranges do nothing.
		cache_t c;
		add(c, 0x2000u, 4);
		expect(c.clear_range(0x2000u, 0x2000u) == 0 && present(c, 0x2000u), "empty range");
		expect(c.clear_range(0x2008u, 0x2000u) == 0 && present(c, 0x2000u), "inverted range");
	}
	printf("METRIC decode-cache-span-unit fail=%d max_insns=%u\n", failures,
	       (unsigned)powerpc_block_info::DECODE_MAX_INSNS);
	return failures ? 1 : 0;
}
