#include "c5_payload_landmark_census.h"
#include <assert.h>

int main()
{
	NsC5PayloadLandmarkCensus c;
	assert(c.core_state == NS_C5_PAYLOAD_CENSUS_IDLE);
	assert(!c.core_fetch(1, 0) && !c.arm(0));
	assert(c.arm(7));
	assert(c.core_state == NS_C5_PAYLOAD_CENSUS_ARMED &&
	       c.vbl_state == NS_C5_PAYLOAD_CENSUS_ARMED);
	assert(!c.core_fetch(8, 0)); // another generation cannot consume this census
	assert(c.core_fetch(7, 0));
	assert(!c.core_fetch(7, 0));
	assert(c.ordered_prefix == 1 && !c.order_broken);
	assert(c.core_fetch(7, 1));
	assert(c.ordered_prefix == 2 && c.first_hit_ordinal[1] == 3);
	assert(c.core_fetch(7, 3));
	assert(c.order_broken && c.ordered_prefix == 2 && c.gap_first_hits == 1);
	assert(c.core_fetch(7, 2));
	assert(c.ordered_prefix == 2 && c.regressive_first_hits == 1);
	assert(c.bitmap == 0x0fu && c.hits[0] == 2 && c.hits[2] == 1);
	assert(!c.core_fetch(7, NsC5PayloadLandmarkCensus::kCoreCount));
	c.vbl_hits = UINT64_MAX; assert(c.vbl_fetch(7));
	c.hits[4] = UINT32_MAX; assert(c.core_fetch(7, 4));
	assert(c.vbl_hits == UINT64_MAX && c.hits[4] == UINT32_MAX);
	assert(c.core_signature_miss(7, 5));
	assert(c.core_state == NS_C5_PAYLOAD_CENSUS_REFUSED_SIGNATURE &&
	       c.core_refused_index == 5);
	assert(!c.core_fetch(7, 5) && !c.core_fetch(7, 8));
	assert(!c.core_signature_miss(7, 6)); // terminal refusal cannot be hidden
	assert(c.vbl_state == NS_C5_PAYLOAD_CENSUS_ARMED); // independent lane
	assert(c.vbl_signature_miss(7));
	assert(c.vbl_state == NS_C5_PAYLOAD_CENSUS_REFUSED_SIGNATURE &&
	       !c.vbl_fetch(7));

	NsC5PayloadLandmarkCensus refused_last;
	assert(refused_last.arm(8));
	for (unsigned i = 0; i + 1 < NsC5PayloadLandmarkCensus::kCoreCount; ++i)
		assert(refused_last.core_fetch(8, i));
	assert(refused_last.core_signature_miss(
		8, NsC5PayloadLandmarkCensus::kCoreCount - 1));
	assert(!refused_last.core_fetch(
		8, NsC5PayloadLandmarkCensus::kCoreCount - 1));
	assert(refused_last.bitmap != 0x1ffu &&
	       refused_last.core_state == NS_C5_PAYLOAD_CENSUS_REFUSED_SIGNATURE);

	c.reset();
	assert(c.arm(9));
	for (unsigned i = 0; i < NsC5PayloadLandmarkCensus::kCoreCount; ++i)
		assert(c.core_fetch(9, i));
	assert(c.ordered_prefix == NsC5PayloadLandmarkCensus::kCoreCount);
	assert(!c.order_broken && c.gap_first_hits == 0 &&
	       c.regressive_first_hits == 0 && c.bitmap == 0x1ffu);
	return 0;
}
