#ifndef NEWSHEEP_FE06_SEGMENT_DIGEST_STATE_H
#define NEWSHEEP_FE06_SEGMENT_DIGEST_STATE_H

#include <stdint.h>
#include <string.h>

enum {
	NS_FE06_DIGEST_PREFIX_EVENTS = 96,
	NS_FE06_DIGEST_SEGMENT_EVENTS = 256,
	NS_FE06_DIGEST_SEGMENTS = 512,
	NS_FE06_DIGEST_HORIZON = NS_FE06_DIGEST_PREFIX_EVENTS +
	                         NS_FE06_DIGEST_SEGMENT_EVENTS * NS_FE06_DIGEST_SEGMENTS
};

enum NsFe06DigestFreeze {
	NS_FE06_DIGEST_LIVE = 0,
	NS_FE06_DIGEST_RETURN_FROZEN,
	NS_FE06_DIGEST_HORIZON_FROZEN,
	NS_FE06_DIGEST_OWNERSHIP_LOSS
};

struct NsFe06NativeTuple {
	uint32_t bpc;
};

struct NsFe06DigestSegment {
	uint64_t path_hash;
	uint32_t rows;
	uint32_t bpc_class[5];
};

struct NsFe06SegmentDigest {
	uint64_t prefix_path_hash;
	NsFe06DigestSegment segments[NS_FE06_DIGEST_SEGMENTS];
	uint32_t generation, expected_return, call_sp, total_events, previous_bpc;
	uint32_t late_close;
	uint16_t segment_count;
	uint8_t active, entered, previous_valid, freeze;

	static uint64_t seed() { return UINT64_C(1469598103934665603); }

	void clear()
	{
		memset(this, 0, sizeof(*this));
		prefix_path_hash = seed();
		for (unsigned i = 0; i < NS_FE06_DIGEST_SEGMENTS; ++i)
			segments[i].path_hash = seed();
	}

	bool begin(uint32_t owner_generation, uint32_t return_pc, uint32_t owner_sp)
	{
		if (freeze != NS_FE06_DIGEST_LIVE && entered) return false;
		if (active) {
			active = 0;
			freeze = NS_FE06_DIGEST_OWNERSHIP_LOSS;
			return false;
		}
		clear();
		generation = owner_generation;
		expected_return = return_pc;
		call_sp = owner_sp;
		active = entered = 1;
		return true;
	}

	static uint64_t word(uint64_t hash, uint32_t value)
	{
		/* Version 1 hashes fixed-width words least-significant byte first.  This
		 * makes manifests host-endian independent; hashes remain fingerprints,
		 * not collision-proof proof of equality. */
		for (unsigned shift = 0; shift != 32; shift += 8) {
			hash ^= (value >> shift) & 0xffu;
			hash *= UINT64_C(1099511628211);
		}
		return hash;
	}

	static unsigned classify(uint32_t bpc)
	{
		if (bpc == 0x6806da44u) return 0;
		if (bpc == 0x6806da60u) return 1;
		if (bpc == 0x6806da6cu) return 2;
		if (bpc >= 0x00f18640u && bpc <= 0x00f18c30u) return 3;
		return 4;
	}

	static void mix(const NsFe06NativeTuple &t, uint64_t &path)
	{
		path = word(path, t.bpc);
	}

	bool record(const NsFe06NativeTuple &t)
	{
		if (!active || freeze != NS_FE06_DIGEST_LIVE) return false;
		/* V1 folds consecutive equal BPCs across the common canonical seams: JIT
		 * block, cached-interpreter block and uncached interpreter instruction.
		 * It is a new path locator, not an identity claim about an older print stream. */
		if (previous_valid && previous_bpc == t.bpc) return true;
		previous_valid = 1;
		previous_bpc = t.bpc;
		const uint32_t event = ++total_events; /* one-based, prefix included */
		if (event <= NS_FE06_DIGEST_PREFIX_EVENTS) {
			mix(t, prefix_path_hash);
		} else {
			const uint32_t index = (event - NS_FE06_DIGEST_PREFIX_EVENTS - 1u) /
			                       NS_FE06_DIGEST_SEGMENT_EVENTS;
			if (index >= NS_FE06_DIGEST_SEGMENTS) {
				active = 0;
				freeze = NS_FE06_DIGEST_HORIZON_FROZEN;
				return false;
			}
			NsFe06DigestSegment &segment = segments[index];
			mix(t, segment.path_hash);
			segment.rows++;
			segment.bpc_class[classify(t.bpc)]++;
			if (segment_count <= index) segment_count = (uint16_t)(index + 1u);
		}
		if (event == NS_FE06_DIGEST_HORIZON) {
			active = 0;
			freeze = NS_FE06_DIGEST_HORIZON_FROZEN;
		}
		return true;
	}

	bool poll_return(uint32_t pc, uint32_t sp, uint32_t owner_generation)
	{
		if (freeze != NS_FE06_DIGEST_LIVE) {
			if (pc == expected_return && sp == call_sp) late_close++;
			return false;
		}
		if (!entered || !active || generation != owner_generation) {
			active = 0;
			freeze = NS_FE06_DIGEST_OWNERSHIP_LOSS;
			return false;
		}
		if (pc != expected_return || sp != call_sp) return false;
		active = 0;
		freeze = NS_FE06_DIGEST_RETURN_FROZEN;
		return true;
	}

	const char *outcome() const
	{
		if (freeze == NS_FE06_DIGEST_RETURN_FROZEN) return "RETURN-FROZEN";
		if (freeze == NS_FE06_DIGEST_HORIZON_FROZEN) return "HORIZON-FROZEN";
		if (freeze == NS_FE06_DIGEST_OWNERSHIP_LOSS) return "OWNERSHIP-LOSS";
		return entered ? "EARLY-INCOMPLETE" : "NOT-ARMED";
	}
};

#endif
