#include "Unix/fe06_segment_digest_state.h"

#include <assert.h>
#include <stdio.h>

static NsFe06NativeTuple row(uint32_t bpc, uint32_t salt)
{
	NsFe06NativeTuple t = {};
	t.bpc = bpc;
	(void)salt;
	return t;
}

int main()
{
	NsFe06SegmentDigest a, b;
	a.clear(); b.clear();
	assert(a.begin(7, 0x4444, 0x8888) && b.begin(7, 0x4444, 0x8888));
	for (unsigned i = 0; i < 96u + 600u; ++i) {
		NsFe06NativeTuple t = row((i & 1u) ? 0x6806da44u : 0x6806da60u, i);
		assert(a.record(t));
		if (i == 96u + 300u) t.bpc = 0x6806da6cu;
		assert(b.record(t));
	}
	assert(a.prefix_path_hash == b.prefix_path_hash);
	assert(a.segments[0].path_hash == b.segments[0].path_hash);
	assert(a.segments[1].path_hash != b.segments[1].path_hash);
	assert(a.segments[2].path_hash == b.segments[2].path_hash);
	assert(a.segments[0].rows == 256 && a.segments[1].rows == 256 &&
	       a.segments[2].rows == 88);
	assert(a.poll_return(0x4444, 0x8888, 7) && !a.record(row(0x6806da6cu, 99)));
	const uint64_t frozen = a.segments[0].path_hash;
	assert(!a.poll_return(0x4444, 0x8888, 7) && a.segments[0].path_hash == frozen);
	assert(a.freeze == NS_FE06_DIGEST_RETURN_FROZEN && a.late_close == 1);

	NsFe06SegmentDigest horizon;
	horizon.clear(); assert(horizon.begin(9, 0x5555, 0x9999));
	for (unsigned i = 0; i < NS_FE06_DIGEST_HORIZON; ++i)
		assert(horizon.record(row((i & 1u) ? 0x6806da44u : 0x6806da60u, i)));
	assert(horizon.freeze == NS_FE06_DIGEST_HORIZON_FROZEN && !horizon.active);
	const uint64_t horizon_frozen = horizon.segments[511].path_hash;
	assert(!horizon.record(row(0x6806da6cu, 1)) &&
	       horizon.segments[511].path_hash == horizon_frozen);
	assert(!horizon.poll_return(0x5555, 0x9999, 9) &&
	       horizon.freeze == NS_FE06_DIGEST_HORIZON_FROZEN && horizon.late_close == 1);

	NsFe06SegmentDigest early;
	early.clear(); assert(early.begin(10, 0x6666, 0xaaaa));
	assert(early.record(row(0x6806da44u, 1)));
	assert(!strcmp(early.outcome(), "EARLY-INCOMPLETE"));
	assert(!early.begin(11, 0x7777, 0xbbbb) &&
	       early.freeze == NS_FE06_DIGEST_OWNERSHIP_LOSS);
	puts("fe06 segment digest state: PASS");
	return 0;
}
