#ifndef NS_C5_PAYLOAD_LANDMARK_CENSUS_H
#define NS_C5_PAYLOAD_LANDMARK_CENSUS_H

#include <stdint.h>
#include <limits.h>

enum NsC5PayloadCensusState {
	NS_C5_PAYLOAD_CENSUS_IDLE = 0,
	NS_C5_PAYLOAD_CENSUS_ARMED,
	NS_C5_PAYLOAD_CENSUS_REFUSED_SIGNATURE
};

static inline const char *NsC5PayloadCensusStateName(NsC5PayloadCensusState state)
{
	switch (state) {
	case NS_C5_PAYLOAD_CENSUS_IDLE: return "IDLE";
	case NS_C5_PAYLOAD_CENSUS_ARMED: return "ARMED";
	case NS_C5_PAYLOAD_CENSUS_REFUSED_SIGNATURE: return "REFUSED-SIGNATURE";
	}
	return "INVALID";
}

struct NsC5PayloadLandmarkCensus {
	static const unsigned kCoreCount = 9;
	NsC5PayloadCensusState core_state, vbl_state;
	uint64_t generation;
	uint16_t bitmap;
	uint32_t hits[kCoreCount];
	uint64_t first_hit_ordinal[kCoreCount];
	uint64_t core_ordinal, vbl_hits;
	unsigned ordered_prefix, gap_first_hits, regressive_first_hits;
	unsigned core_refused_index;
	int highest_first_index;
	bool order_broken;

	NsC5PayloadLandmarkCensus() { reset(); }
	void reset() {
		core_state = vbl_state = NS_C5_PAYLOAD_CENSUS_IDLE;
		generation = 0; bitmap = 0; core_ordinal = vbl_hits = 0;
		ordered_prefix = gap_first_hits = regressive_first_hits = 0;
		core_refused_index = kCoreCount;
		highest_first_index = -1; order_broken = false;
		for (unsigned i = 0; i < kCoreCount; ++i) {
			hits[i] = 0; first_hit_ordinal[i] = 0;
		}
	}
	static void saturating_inc64(uint64_t &value) {
		if (value != UINT64_MAX) ++value;
	}
	static void saturating_inc32(uint32_t &value) {
		if (value != UINT32_MAX) ++value;
	}
	bool arm(uint64_t g) {
		if (core_state != NS_C5_PAYLOAD_CENSUS_IDLE ||
		    vbl_state != NS_C5_PAYLOAD_CENSUS_IDLE || !g)
			return false;
		generation = g;
		core_state = vbl_state = NS_C5_PAYLOAD_CENSUS_ARMED;
		return true;
	}
	bool core_signature_miss(uint64_t g, unsigned index) {
		if (core_state != NS_C5_PAYLOAD_CENSUS_ARMED || g != generation ||
		    index >= kCoreCount)
			return false;
		core_refused_index = index;
		core_state = NS_C5_PAYLOAD_CENSUS_REFUSED_SIGNATURE;
		return true;
	}
	bool vbl_signature_miss(uint64_t g) {
		if (vbl_state != NS_C5_PAYLOAD_CENSUS_ARMED || g != generation)
			return false;
		vbl_state = NS_C5_PAYLOAD_CENSUS_REFUSED_SIGNATURE;
		return true;
	}
	bool vbl_fetch(uint64_t g) {
		if (vbl_state != NS_C5_PAYLOAD_CENSUS_ARMED || g != generation)
			return false;
		saturating_inc64(vbl_hits); return true;
	}
	bool core_fetch(uint64_t g, unsigned index) {
		if (core_state != NS_C5_PAYLOAD_CENSUS_ARMED || g != generation ||
		    index >= kCoreCount)
			return false;
		saturating_inc64(core_ordinal);
		saturating_inc32(hits[index]);
		const uint16_t bit = (uint16_t)(1u << index);
		if (bitmap & bit) return false;
		bitmap |= bit;
		first_hit_ordinal[index] = core_ordinal;
		if (highest_first_index >= 0 && index < (unsigned)highest_first_index)
			++regressive_first_hits;
		if (!order_broken && index == ordered_prefix)
			++ordered_prefix;
		else {
			if (index > ordered_prefix) ++gap_first_hits;
			order_broken = true;
		}
		if ((int)index > highest_first_index) highest_first_index = (int)index;
		return true;
	}
};

#endif
