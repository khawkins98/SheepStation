#include "c5_return_trajectory_latch.h"
#include <assert.h>

int main()
{
	NsC5ReturnTrajectoryLatch r;
	assert(!r.raw_position(1, 0x3002));
	assert(r.arm(7, 0x1000, 0x2000, 0x3000, 31760, 0x60e49e8a, 0x8000));
	assert(!r.arm(8, 0x1000, 0x2000, 0x3000, 31760, 0x60e49e8a, 0x8000));
	r.reset();
	assert(r.arm(7, 0x1000, 0x2000, 0x3000, 31760, 0x60e49e8a, 0x8000));
	assert(r.owner(7, 0x2000, 0x3000, 31760, 0x60e49e8a));
	assert(!r.owner(8, 0x2000, 0x3000, 31760, 0x60e49e8a));
	assert(!r.owner(7, 0x2000, 0x3002, 31760, 0x60e49e8a));
	assert(r.raw_position(7, 0x3002));
	assert(!r.raw_position(7, 0x3002));
	assert(r.raw_position(7, 0x3004));
	assert(!r.raw_position(7, 0x3000)); // r24 is PC+2, never the body start
	assert(!r.raw_position(7, 0x3001));
	assert(r.raw_position(7, 0x3000 + 31760)); // final instruction's raw r24
	assert(!r.raw_position(7, 0x3000 + 31762));
	assert(!r.payload_return(8, 0x3242, 0x7ffc, 0));
	assert(r.stage == NS_C5_RETURN_REFUSED); // generation cross-consumption

	r.reset(); assert(r.arm(8, 0x1000, 1, 0x3000, 31760, 2, 0x8000));
	for (unsigned i = 0; i < NsC5ReturnTrajectoryLatch::kLeaderCap; ++i)
		assert(r.raw_position(8, 0x3002 + i * 2u));
	assert(!r.raw_position(8, 0x3082));
	assert(!r.raw_position(8, 0x3084));
	assert(r.raw_position_count == NsC5ReturnTrajectoryLatch::kLeaderCap &&
	       r.raw_position_overflow == 1);
	assert(r.rejects == 0 && r.stage == NS_C5_RETURN_TARGET_PENDING);
	assert(!r.trajectory_complete());

	r.reset(); assert(r.arm(9, 0x1000, 1, 0x3000, 31760, 2, 0x8000));
	assert(r.payload_return(9, 0x3242, 0x7fec, 0x3f));
	assert(!r.payload_return(9, 0x3242, 0x7fec, 0x3f)); // exact duplicate
	assert(!r.helper_rts(9, 0x3246, 0x7ffc, 0x2fc2));
	assert(r.stage == NS_C5_RETURN_REFUSED); // wrong saved continuation

	r.reset(); assert(r.arm(10, 0x1000, 1, 0x3000, 31760, 2, 0x8000));
	assert(r.payload_return(10, 0x3242, 0x7fec, 0x3f));
	assert(r.helper_rts(10, 0x3246, 0x7ffc, 0x2fc0));
	assert(!r.helper_rts(10, 0x3246, 0x7ffc, 0x2fc0));
	assert(r.caller_cont(10, 0x2fc0, 0x8000, 0x3f));
	assert(!r.caller_cont(10, 0x2fc0, 0x8000, 0x3f));
	assert(r.return_reached());
	assert(r.stage == NS_C5_RETURN_CALLER_CONT);
	assert(r.trajectory_complete());

	r.reset(); assert(r.arm(15, 0x1000, 1, 0xfffffff0u, 16, 2, 0x8000));
	assert(!r.raw_position(15, 0)); // body+size wraps only outside uint32_t
	assert(r.raw_position(15, 0xfffffff2u));
	assert(r.raw_position(15, 0xfffffffeu));
	assert(!r.raw_position(15, 0xffffffffu));

	r.reset(); assert(r.arm(12, 0x1000, 1, 0x3000, 31760, 2, 0x8000));
	assert(r.payload_return(12, 0x3242, 0x7fec, 0x3f));
	assert(!r.payload_return(12, 0x3242, 0x7fec, 0x40));
	assert(r.stage == NS_C5_RETURN_REFUSED); // changed duplicate
	r.reset(); assert(r.arm(13, 0x1000, 1, 0x3000, 31760, 2, 0x8000));
	assert(r.payload_return(13, 0x3242, 0x7fec, 0x3f));
	assert(r.helper_rts(13, 0x3246, 0x7ffc, 0x2fc0));
	assert(!r.caller_cont(13, 0x2fc0, 0x8002, 0x3f));
	assert(r.stage == NS_C5_RETURN_REFUSED); // wrong caller tuple
	r.reset(); assert(r.arm(14, 0x1000, 1, 0x3000, 31760, 2, 0x8000));
	assert(r.payload_return(14, 0x3242, 0x7fec, 0x3f));
	assert(!r.helper_rts(14, 0x3246, 0x7ff8, 0x2fc0));
	assert(r.stage == NS_C5_RETURN_REFUSED); // MOVEM did not restore four registers

	r.reset(); assert(r.arm(11, 0x1000, 1, 0x3000, 31760, 2, 0x8000));
	assert(!r.helper_rts(11, 0x3246, 0x7ffc, 0x2fc0)); // stage skip
	r.reset(); assert(!r.arm(1, 0xffffffffu, 1, 1, 1, 1, 1) ||
	                  !r.payload_return(1, 0x2241, 1, 0));
	return 0;
}
