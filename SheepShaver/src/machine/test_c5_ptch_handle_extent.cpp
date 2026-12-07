#include "c5_ptch_handle_extent.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { assert(x); ++checks; } while (0)

static void put_be32(uint8_t *memory, uint32_t off, uint32_t value)
{
	const uint32_t raw = __builtin_bswap32(value);
	memcpy(memory + off, &raw, sizeof(raw));
}

struct Arm {
	uint32_t base, size, zone, handle, mp, block;
	uint8_t memory[0x60000];
	uint64_t translated;

	explicit Arm(uint32_t ram_base) : base(ram_base), size(sizeof(memory)),
		zone(ram_base + 0x400u), handle(ram_base + 0x305cu),
		mp(ram_base + 0x5000u), block(mp - 0x10u), memory(),
		translated((uintptr_t)memory - (uint64_t)ram_base)
	{
		put(handle, mp);
		put(block + 4u, 0xaba00004u);
		put(mp - 8u, 0x7c20u);
		put(mp - 4u, handle - zone);
		put(zone, base + size);
		put(zone + 0x18u, block - 1u);
		put(zone + 0x40u, block + 1u);
		put(zone + 0x24u, 0);
	}

	void put(uint32_t ea, uint32_t value) { put_be32(memory, ea - base, value); }
	NsC5PtchHandleExtentResult run(uint32_t *out_mp = 0, uint32_t *out_size = 0,
		NsC5PtchHandleExtentReceipt *receipt = 0)
	{
		uint32_t sink_mp = 0, sink_size = 0;
		return NsC5PtchHandleExtent(translated, base, size, zone, handle,
			out_mp ? out_mp : &sink_mp, out_size ? out_size : &sink_size, receipt);
	}
};

static void run_common(uint32_t ram_base)
{
	Arm a(ram_base);
	uint32_t mp = 0xfeedfaceu, size = 0xc001d00du;
	NsC5PtchHandleExtentReceipt r;
	CHECK(a.run(&mp, &size, &r) == NS_C5_PTCH_EXTENT_OK);
	CHECK(mp == a.mp && size == 0x7c10u);
	CHECK(r.mp_valid && r.header_valid && r.zone_valid && r.free_node_valid);
	CHECK(r.raw_tag == 0xaba00004u && r.raw_size == 0x7c20u &&
	      r.raw_backlink == a.handle - a.zone);
	CHECK(r.syszone == a.zone && r.bklim == a.base + a.size && r.free_steps == 1u);
	CHECK(strcmp(NsC5PtchHandleExtentResultName(NS_C5_PTCH_EXTENT_FREE_NODE_CONTAINS),
	             "free_node_contains") == 0);

	a.put(a.handle, a.base + 8u);
	CHECK(a.run(&mp, &size) == NS_C5_PTCH_EXTENT_MASTER_POINTER_RANGE);
	a.put(a.handle, a.mp);
	a.put(a.block + 4u, 0xaaa00004u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_TAG);
	a.put(a.block + 4u, 0xab200004u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_FLAG);
	a.put(a.block + 4u, 0xaba00004u);
	a.put(a.mp - 4u, a.handle - a.zone + 4u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_BACKLINK);
	a.put(a.mp - 4u, a.handle - a.zone);
	a.put(a.mp - 8u, 0);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_ZERO_SIZE);
	a.put(a.mp - 8u, 0x10u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_BLOCK_SIZE);
	a.put(a.mp - 8u, 0x21u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_BLOCK_SIZE);
	a.put(a.mp - 8u, 0x7c20u);

	/* Exact and inclusive-edge free nodes are rejections, at any depth. */
	Arm root_exact(ram_base);
	root_exact.mp = root_exact.zone + 0x10u;
	root_exact.block = root_exact.zone;
	root_exact.put(root_exact.handle, root_exact.mp);
	root_exact.put(root_exact.zone, root_exact.base + root_exact.size);
	root_exact.put(root_exact.block + 4u, 0xaba00004u);
	root_exact.put(root_exact.mp - 8u, 0x100u);
	root_exact.put(root_exact.mp - 4u, root_exact.handle - root_exact.zone);
	CHECK(root_exact.run() == NS_C5_PTCH_EXTENT_FREE_NODE_EXACT);
	a.put(a.zone + 0x24u, a.block);
	a.put(a.block + 0x18u, a.block);
	a.put(a.block + 0x40u, a.block);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_FREE_NODE_EXACT);
	const uint32_t child = a.base + 0x12000u;
	a.put(a.zone + 0x24u, child);
	a.put(child + 0x18u, a.block);
	a.put(child + 0x40u, a.block + 0x20u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_FREE_NODE_CONTAINS);
	a.put(child + 0x18u, a.block - 0x20u);
	a.put(child + 0x40u, a.block);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_FREE_NODE_CONTAINS);

	/* Root miss follows +20; null means the allocated block was not free. */
	a.put(a.zone + 0x18u, a.block + 1u);
	a.put(a.zone + 0x40u, a.block + 2u);
	a.put(a.zone + 0x20u, 0);
	CHECK(a.run(&mp, &size, &r) == NS_C5_PTCH_EXTENT_ROOT_NOT_CONTAINING);
	CHECK(r.root_valid && !r.root_contains && r.free_steps == 1u);
	a.put(a.zone + 0x20u, child);
	a.put(child + 0x18u, a.block);
	a.put(child + 0x40u, a.block);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_FREE_NODE_CONTAINS);
	a.put(a.zone + 0x20u, a.zone);
	CHECK(a.run(&mp, &size, &r) == NS_C5_PTCH_EXTENT_WALK_INCOMPLETE);
	CHECK(r.walk_failure == NS_C5_PTCH_WALK_CYCLE);
	a.put(a.zone + 0x20u, 0);
	a.put(a.zone + 0x18u, 2u);
	a.put(a.zone + 0x40u, 1u);
	CHECK(a.run(&mp, &size, &r) == NS_C5_PTCH_EXTENT_WALK_INCOMPLETE);
	CHECK(r.walk_failure == NS_C5_PTCH_WALK_MALFORMED_BOUNDS);
	a.put(a.zone + 0x18u, a.block - 1u);
	a.put(a.zone + 0x40u, a.block + 1u);
	a.put(a.zone + 0x24u, a.base + a.size - 0x20u);
	CHECK(a.run(&mp, &size, &r) == NS_C5_PTCH_EXTENT_WALK_INCOMPLETE);
	CHECK(r.walk_failure == NS_C5_PTCH_WALK_NODE_RANGE);

	/* bkLim is exclusive, can equal ram_end, and is never dereferenced. */
	a.put(a.zone + 0x18u, a.block - 1u);
	a.put(a.zone + 0x40u, a.block + 1u);
	a.put(a.zone + 0x24u, 0);
	a.put(a.zone, a.base + a.size);
	a.put(a.zone + 0x24u, 0);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_OK);
	a.put(a.zone, a.mp - 12u + 0x7c20u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_OK);
	a.put(a.zone, a.mp - 12u + 0x7c20u - 1u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_PAYLOAD_RANGE);
	a.put(a.zone, a.base + a.size + 1u);
	CHECK(a.run() == NS_C5_PTCH_EXTENT_BKLIM);

	NsC5PtchHandleExtentReceipt unavailable;
	Arm bad_zone(ram_base);
	bad_zone.zone = bad_zone.base + bad_zone.size - 0x20u;
	CHECK(bad_zone.run(&mp, &size, &unavailable) == NS_C5_PTCH_EXTENT_SYSZONE_RANGE);
	CHECK(unavailable.mp_valid && unavailable.header_valid &&
	      !unavailable.zone_valid && !unavailable.free_node_valid);

	mp = 1; size = 2;
	CHECK(NsC5PtchHandleExtent(a.translated, a.base, a.size, a.zone,
	      a.base - 4u, &mp, &size, &unavailable) == NS_C5_PTCH_EXTENT_HANDLE_RANGE);
	CHECK(!unavailable.mp_valid && !unavailable.header_valid &&
	      !unavailable.zone_valid && !unavailable.free_node_valid);
	CHECK(mp == 1u && size == 2u);
}

static void run_golden_backlinks()
{
	/* Strong measured vectors exercise the real header arithmetic.  The
	 * preseeded TheGDevice tuple is deliberately omitted as weak evidence. */
	const uint32_t handles[] = { 0x43000u, 0x43330u, 0x4305cu };
	const uint32_t backs[] = { 0x3000u, 0x3330u, 0x305cu };
	for (unsigned i = 0; i < 3u; ++i) {
		Arm a(0);
		a.zone = 0x40000u;
		a.handle = handles[i];
		a.mp = 0x4d150u;
		a.block = a.mp - 0x10u;
		a.put(a.handle, a.mp);
		a.put(a.block + 4u, 0xaba00004u);
		a.put(a.mp - 8u, 0x7c20u);
		a.put(a.mp - 4u, backs[i]);
		a.put(a.zone, a.base + a.size);
		a.put(a.zone + 0x18u, a.block - 1u);
		a.put(a.zone + 0x40u, a.block + 1u);
		a.put(a.zone + 0x24u, 0);
		NsC5PtchHandleExtentReceipt r;
		CHECK(a.run(0, 0, &r) == NS_C5_PTCH_EXTENT_OK);
		CHECK(r.raw_backlink == backs[i] && a.handle - r.syszone == backs[i]);
	}
}

static void run_live_resource_extent()
{
	/* Live installer boot/2: the ISO independently owns 0x3fe0 bytes while
	 * the surrounding Figment block records header-inclusive 0x3ff0. */
	Arm a(0);
	a.put(a.mp - 8u, 0x3ff0u);
	uint32_t mp = 0, payload = 0;
	NsC5PtchHandleExtentReceipt r;
	CHECK(a.run(&mp, &payload, &r) == NS_C5_PTCH_EXTENT_OK);
	CHECK(mp == a.mp && r.raw_size == 0x3ff0u && payload == 0x3fe0u);
}

static void run_size_correction_vectors()
{
	uint32_t logical = 0;
	CHECK(NsC5PtchLogicalSize(0xaba00004u, 0x3ff0u, &logical));
	CHECK(logical == 0x3fe0u);
	/* Archive live allocation: NewHandle(0xfc) rounded to physical 0x110;
	 * the tag correction 8 preserves the requested, non-aligned size. */
	CHECK(NsC5PtchLogicalSize(0xab000008u, 0x110u, &logical));
	CHECK(logical == 0xfcu);
	CHECK(!NsC5PtchLogicalSize(0xaba00004u, 0x3ff1u, &logical));
	CHECK(!NsC5PtchLogicalSize(0xaba00004u, 0x10u, &logical));
}

static void run_cap()
{
	Arm a(0);
	a.put(a.zone + 0x18u, a.block + 1u);
	a.put(a.zone + 0x40u, a.block + 2u);
	uint32_t node = 0x1000u;
	a.put(a.zone + 0x20u, node);
	for (unsigned i = 0; i < 64u; ++i) {
		a.put(node + 0x18u, a.block + 1u);
		a.put(node + 0x40u, a.block + 2u);
		a.put(node + 0x20u, node + 0x50u);
		node += 0x50u;
	}
	NsC5PtchHandleExtentReceipt r;
	CHECK(a.run(0, 0, &r) == NS_C5_PTCH_EXTENT_WALK_INCOMPLETE);
	CHECK(r.walk_failure == NS_C5_PTCH_WALK_CAP && r.free_steps == 64u);
}

int main()
{
	run_common(0);
	run_common(0x10000000u);
	run_golden_backlinks();
	run_live_resource_extent();
	run_size_correction_vectors();
	run_cap();
	printf("test_c5_ptch_handle_extent: PASS (%u checks)\n", checks);
	return 0;
}
