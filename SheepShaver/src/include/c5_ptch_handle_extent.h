#ifndef NS_C5_PTCH_HANDLE_EXTENT_H
#define NS_C5_PTCH_HANDLE_EXTENT_H

#include <stdint.h>
#include <string.h>

enum NsC5PtchHandleExtentResult {
	NS_C5_PTCH_EXTENT_OK = 0,
	NS_C5_PTCH_EXTENT_HANDLE_RANGE,
	NS_C5_PTCH_EXTENT_MASTER_POINTER_RANGE,
	NS_C5_PTCH_EXTENT_LOWMEM_UNAVAILABLE,
	NS_C5_PTCH_EXTENT_TAG,
	NS_C5_PTCH_EXTENT_FLAG,
	NS_C5_PTCH_EXTENT_BACKLINK,
	NS_C5_PTCH_EXTENT_ZERO_SIZE,
	NS_C5_PTCH_EXTENT_BLOCK_SIZE,
	NS_C5_PTCH_EXTENT_SYSZONE_RANGE,
	NS_C5_PTCH_EXTENT_BKLIM,
	NS_C5_PTCH_EXTENT_PAYLOAD_RANGE,
	NS_C5_PTCH_EXTENT_FREE_NODE_EXACT,
	NS_C5_PTCH_EXTENT_FREE_NODE_CONTAINS,
	NS_C5_PTCH_EXTENT_ROOT_NOT_CONTAINING,
	NS_C5_PTCH_EXTENT_WALK_INCOMPLETE
};

enum NsC5PtchWalkFailure {
	NS_C5_PTCH_WALK_NONE = 0,
	NS_C5_PTCH_WALK_NODE_RANGE,
	NS_C5_PTCH_WALK_MALFORMED_BOUNDS,
	NS_C5_PTCH_WALK_CYCLE,
	NS_C5_PTCH_WALK_CAP
};

struct NsC5PtchHandleExtentReceipt {
	bool mp_valid;
	bool header_valid;
	bool zone_valid;
	bool root_valid;
	bool root_contains;
	bool free_node_valid;
	bool free_bounds_valid;
	bool free_steps_valid;
	uint32_t mp;
	uint32_t raw_tag;
	uint32_t raw_size;
	uint32_t raw_backlink;
	uint32_t syszone;
	uint32_t bklim;
	/* free_node is the current/last range-checked node.  Its bounds are valid
	 * only with free_bounds_valid; exact/range failures deliberately leave
	 * unavailable fields rather than synthesizing node metadata. */
	uint32_t free_node;
	uint32_t free_lo;
	uint32_t free_hi;
	uint32_t free_steps;
	NsC5PtchWalkFailure walk_failure;
};

static inline const char *NsC5PtchHandleExtentResultName(
	NsC5PtchHandleExtentResult result)
{
	switch (result) {
	case NS_C5_PTCH_EXTENT_OK: return "ok";
	case NS_C5_PTCH_EXTENT_HANDLE_RANGE: return "handle_range";
	case NS_C5_PTCH_EXTENT_MASTER_POINTER_RANGE: return "master_pointer_range";
	case NS_C5_PTCH_EXTENT_LOWMEM_UNAVAILABLE: return "lowmem_unavailable";
	case NS_C5_PTCH_EXTENT_TAG: return "tag";
	case NS_C5_PTCH_EXTENT_FLAG: return "flag";
	case NS_C5_PTCH_EXTENT_BACKLINK: return "backlink";
	case NS_C5_PTCH_EXTENT_ZERO_SIZE: return "zero_size";
	case NS_C5_PTCH_EXTENT_BLOCK_SIZE: return "block_size";
	case NS_C5_PTCH_EXTENT_SYSZONE_RANGE: return "syszone_range";
	case NS_C5_PTCH_EXTENT_BKLIM: return "bklim";
	case NS_C5_PTCH_EXTENT_PAYLOAD_RANGE: return "payload_range";
	case NS_C5_PTCH_EXTENT_FREE_NODE_EXACT: return "free_node_exact";
	case NS_C5_PTCH_EXTENT_FREE_NODE_CONTAINS: return "free_node_contains";
	case NS_C5_PTCH_EXTENT_ROOT_NOT_CONTAINING: return "root_not_containing";
	case NS_C5_PTCH_EXTENT_WALK_INCOMPLETE: return "walk_incomplete";
	}
	return "unknown";
}

static inline bool NsC5PtchRamExtent(uint32_t ram_base, uint32_t ram_size,
	uint32_t ea, uint32_t bytes)
{
	const uint64_t lo = ram_base, hi = (uint64_t)ram_base + ram_size;
	return ea >= lo && (uint64_t)ea + bytes <= hi;
}

static inline uint32_t NsC5PtchReadBE32(uint64_t memory_base, uint32_t ea)
{
	uint32_t raw;
	memcpy(&raw, (const void *)(uintptr_t)(memory_base + ea), sizeof(raw));
	return __builtin_bswap32(raw);
}

/* Figment stores the aligned physical block extent at mp-8. GetHandleSize
 * removes the 12-byte fixed framing plus the tag's low-byte size correction.
 * For tag correction 4 this happens to equal raw_size-16, but that shortcut is
 * false for ordinary non-aligned requests (for example NewHandle(0xfc)). */
static inline bool NsC5PtchLogicalSize(uint32_t raw_tag, uint32_t raw_size,
	uint32_t *logical_size_out)
{
	if (!logical_size_out || (raw_size & 0x0fu)) return false;
	const uint32_t correction = raw_tag & 0xffu;
	const uint32_t overhead = 12u + correction;
	if (raw_size <= overhead) return false;
	*logical_size_out = raw_size - overhead;
	return true;
}

/* Validate the classic MemMgr relocatable-block identity without consulting
 * emulator globals.  Keeping the exact range/tag/backlink contract pure lets a
 * non-guest test reject malformed Handles before a zero downstream receipt is
 * mistaken for evidence that the payload did not execute. */
static inline NsC5PtchHandleExtentResult NsC5PtchHandleExtent(
	uint64_t memory_base, uint32_t ram_base, uint32_t ram_size,
	uint32_t syszone, uint32_t handle, uint32_t *mp_out, uint32_t *size_out,
	NsC5PtchHandleExtentReceipt *receipt = 0)
{
	static const unsigned kFreeTreeStepCap = 64u;
	if (receipt) memset(receipt, 0, sizeof(*receipt));
	if (!NsC5PtchRamExtent(ram_base, ram_size, handle, 4))
		return NS_C5_PTCH_EXTENT_HANDLE_RANGE;
	const uint32_t mp = NsC5PtchReadBE32(memory_base, handle);
	if (receipt) {
		receipt->mp_valid = true;
		receipt->mp = mp;
	}
	if (!NsC5PtchRamExtent(ram_base, ram_size, mp, 1) ||
	    (uint64_t)mp < (uint64_t)ram_base + 16u)
		return NS_C5_PTCH_EXTENT_MASTER_POINTER_RANGE;
	const uint32_t raw_tag = NsC5PtchReadBE32(memory_base, mp - 12u);
	const uint32_t raw_size = NsC5PtchReadBE32(memory_base, mp - 8u);
	const uint32_t raw_backlink = NsC5PtchReadBE32(memory_base, mp - 4u);
	if (receipt) {
		receipt->header_valid = true;
		receipt->raw_tag = raw_tag;
		receipt->raw_size = raw_size;
		receipt->raw_backlink = raw_backlink;
	}
	const uint32_t tag = raw_tag;
	/* Figment's mp-8 word spans the tag/header, payload and trailing correction
	 * beginning at mp-12; it is not GetHandleSize's payload result.  The ROM's
	 * free-tree comparison key is the distinct administrative word at mp-16. */
	const uint32_t block_size = raw_size;
	const uint32_t backlink = raw_backlink;
	/* The exact C5 ROM check at 0x50037e10 requires AB.  Another ROM site
	 * masks bit 6 and can admit EB, but measured C5 blocks are AB. */
	if ((tag >> 24) != 0xabu) return NS_C5_PTCH_EXTENT_TAG;
	if ((tag & 0x00800000u) == 0) return NS_C5_PTCH_EXTENT_FLAG;
	if (!NsC5PtchRamExtent(ram_base, ram_size, syszone, 0x44u))
		return NS_C5_PTCH_EXTENT_SYSZONE_RANGE;
	const uint32_t bklim = NsC5PtchReadBE32(memory_base, syszone);
	if (receipt) {
		receipt->zone_valid = true;
		receipt->syszone = syszone;
		receipt->bklim = bklim;
	}
	if (backlink != handle - syszone)
		return NS_C5_PTCH_EXTENT_BACKLINK;
	/* The cited ROM identity routine does not authenticate mp-8, blockbase >=
	 * SysZone, or payload <= bkLim.  Retain these in-house observer tightenings
	 * only to bound hashing/execution; the separate [0x1e10] ceiling is not
	 * modelled here. */
	if (block_size == 0) return NS_C5_PTCH_EXTENT_ZERO_SIZE;
	/* The allocator advances and splits on 16-byte block extents.  Decode the
	 * logical size exactly; never round malformed geometry into a payload. */
	uint32_t payload_size = 0;
	if (!NsC5PtchLogicalSize(tag, block_size, &payload_size))
		return NS_C5_PTCH_EXTENT_BLOCK_SIZE;
	const uint64_t ram_end = (uint64_t)ram_base + ram_size;
	if (bklim < syszone || (uint64_t)bklim > ram_end)
		return NS_C5_PTCH_EXTENT_BKLIM;
	const uint32_t headerbase = mp - 12u;
	if (headerbase < syszone || (uint64_t)headerbase + block_size > bklim)
		return NS_C5_PTCH_EXTENT_PAYLOAD_RANGE;
	/* The exact ROM free-tree predicate uses mp-16 as its comparison key.  It
	 * precedes, and is not included in, the mp-8 extent bounded above. */
	const uint32_t blockbase = mp - 16u;

	/* Mirror the exact single-path walk at ROM 0x50037d20: inclusive bounds,
	 * +24 when contained and +20 otherwise.  Non-root containment is rejected
	 * as a loud #201-class live-block-in-free-node finding; it is not evidence
	 * for an unproven nested-zone model.  This R2 path mirrors ROM, but does
	 * not prove absence from the entire free tree because it intentionally is
	 * not a DFS. */
	uint32_t node = syszone;
	uint32_t seen[kFreeTreeStepCap];
	unsigned steps = 0;
	bool root_contained = false;
	while (node) {
		if (steps == kFreeTreeStepCap) {
			if (receipt) receipt->walk_failure = NS_C5_PTCH_WALK_CAP;
			return NS_C5_PTCH_EXTENT_WALK_INCOMPLETE;
		}
		for (unsigned i = 0; i < steps; ++i)
			if (seen[i] == node) {
				if (receipt) receipt->walk_failure = NS_C5_PTCH_WALK_CYCLE;
				return NS_C5_PTCH_EXTENT_WALK_INCOMPLETE;
			}
		seen[steps++] = node;
		if (!NsC5PtchRamExtent(ram_base, ram_size, node, 0x44u)) {
			if (receipt) receipt->walk_failure = NS_C5_PTCH_WALK_NODE_RANGE;
			return NS_C5_PTCH_EXTENT_WALK_INCOMPLETE;
		}
		if (receipt) {
			receipt->free_node_valid = true;
			receipt->free_node = node;
			receipt->free_steps_valid = true;
			receipt->free_steps = steps;
		}
		if (node == blockbase)
			return NS_C5_PTCH_EXTENT_FREE_NODE_EXACT;
		const uint32_t lo = NsC5PtchReadBE32(memory_base, node + 0x18u);
		const uint32_t hi = NsC5PtchReadBE32(memory_base, node + 0x40u);
		const bool contained = lo <= blockbase && blockbase <= hi;
		if (receipt) {
			receipt->free_bounds_valid = true;
			receipt->free_lo = lo;
			receipt->free_hi = hi;
			if (steps == 1u) {
				receipt->root_valid = true;
				receipt->root_contains = contained;
			}
		}
		/* The ROM does not visibly reject inverted scalar bounds.  Fail closed
		 * instead of skipping a malformed node and manufacturing a clean walk. */
		if (lo > hi) {
			if (receipt) receipt->walk_failure = NS_C5_PTCH_WALK_MALFORMED_BOUNDS;
			return NS_C5_PTCH_EXTENT_WALK_INCOMPLETE;
		}
		if (steps == 1u) root_contained = contained;
		if (node != syszone && lo <= blockbase && blockbase <= hi)
			return NS_C5_PTCH_EXTENT_FREE_NODE_CONTAINS;
		node = NsC5PtchReadBE32(memory_base,
			                        node + (contained ? 0x24u : 0x20u));
	}
	if (!root_contained)
		/* R3 is deliberately stricter than the ROM caller: ROM skips a not-found
		 * free node, while this observer rejects it fail-closed. */
		return NS_C5_PTCH_EXTENT_ROOT_NOT_CONTAINING;
	*mp_out = mp;
	*size_out = payload_size;
	return NS_C5_PTCH_EXTENT_OK;
}

#endif
