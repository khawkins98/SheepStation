#ifndef NS_C5_RETURN_TRAJECTORY_LATCH_H
#define NS_C5_RETURN_TRAJECTORY_LATCH_H

#include <stdint.h>

enum NsC5ReturnTrajectoryStage {
	NS_C5_RETURN_IDLE = 0,
	NS_C5_RETURN_TARGET_PENDING,
	NS_C5_RETURN_PAYLOAD_RETURN,
	NS_C5_RETURN_HELPER_RTS,
	NS_C5_RETURN_CALLER_CONT,
	NS_C5_RETURN_REFUSED = 9
};

/* A passive projection of an already-authenticated Boot3 transaction.  This
 * object never discovers an address: the transaction owner supplies one frozen
 * generation, relocation origin and returned Handle/body extent. */
struct NsC5ReturnTrajectoryLatch {
	static const unsigned kLeaderCap = 64;
	NsC5ReturnTrajectoryStage stage;
	uint64_t generation;
	uint32_t origin, handle, body, body_size, body_hash;
	uint32_t target_sp, payload_return_sp, payload_d0, helper_sp, caller_sp;
	uint32_t raw_positions[kLeaderCap];
	unsigned raw_position_count;
	uint64_t raw_position_overflow, rejects;

	NsC5ReturnTrajectoryLatch() { reset(); }
	void reset() {
		stage = NS_C5_RETURN_IDLE; generation = 0;
		origin = handle = body = body_size = body_hash = 0;
		target_sp = payload_return_sp = payload_d0 = helper_sp = caller_sp = 0;
		raw_position_count = 0; raw_position_overflow = rejects = 0;
		for (unsigned i = 0; i < kLeaderCap; ++i) raw_positions[i] = 0;
	}
	bool refuse() { ++rejects; stage = NS_C5_RETURN_REFUSED; return false; }
	bool arm(uint64_t g, uint32_t o, uint32_t h, uint32_t b,
	         uint32_t size, uint32_t hash, uint32_t sp) {
		if (stage != NS_C5_RETURN_IDLE || !g || !o || !h || !b || !size || !hash || !sp)
			return refuse();
		generation = g; origin = o; handle = h; body = b;
		body_size = size; body_hash = hash; target_sp = sp;
		stage = NS_C5_RETURN_TARGET_PENDING; return true;
	}
	bool owner(uint64_t g, uint32_t h, uint32_t b, uint32_t size,
	           uint32_t hash) const {
		return stage != NS_C5_RETURN_IDLE && stage != NS_C5_RETURN_REFUSED &&
		       g == generation && h == handle && b == body &&
		       size == body_size && hash == body_hash;
	}
	bool return_reached() const { return stage == NS_C5_RETURN_CALLER_CONT; }
	bool trajectory_complete() const { return return_reached() &&
		raw_position_overflow == 0; }
	bool raw_position(uint64_t g, uint32_t r24) {
		const uint64_t lo = (uint64_t)body + 2u;
		const uint64_t hi = (uint64_t)body + body_size;
		if (stage != NS_C5_RETURN_TARGET_PENDING || g != generation ||
		    (uint64_t)r24 < lo || (uint64_t)r24 > hi || ((r24 - body) & 1u))
			return false;
		const uint32_t off = r24 - body;
		if (raw_position_count && raw_positions[raw_position_count - 1] == off) return false;
		/* The retained prefix is the evidence; after the first overflow, later
		 * callbacks are a constant no-op rather than millions of counter writes. */
		if (raw_position_count == kLeaderCap) {
			if (!raw_position_overflow) raw_position_overflow = 1;
			return false;
		}
		raw_positions[raw_position_count++] = off; return true;
	}
	bool payload_return(uint64_t g, uint32_t pc, uint32_t sp, uint32_t d0) {
		if (stage == NS_C5_RETURN_PAYLOAD_RETURN && g == generation &&
		    pc == origin + 0x2242u && sp == payload_return_sp && d0 == payload_d0)
			return false;
		if (stage != NS_C5_RETURN_TARGET_PENDING || g != generation ||
		    origin > 0xffffddbdu || pc != origin + 0x2242u || !sp)
			return refuse();
		payload_return_sp = sp; payload_d0 = d0;
		stage = NS_C5_RETURN_PAYLOAD_RETURN; return true;
	}
	bool helper_rts(uint64_t g, uint32_t pc, uint32_t sp, uint32_t stack_return) {
		if (stage == NS_C5_RETURN_HELPER_RTS && g == generation &&
		    pc == origin + 0x2246u && sp == helper_sp) return false;
		if (stage != NS_C5_RETURN_PAYLOAD_RETURN || g != generation ||
		    origin > 0xffffddb9u || pc != origin + 0x2246u || !sp ||
		    payload_return_sp > 0xffffffefu || sp != payload_return_sp + 16u ||
		    origin > 0xffffe03fu || stack_return != origin + 0x1fc0u)
			return refuse();
		helper_sp = sp; stage = NS_C5_RETURN_HELPER_RTS; return true;
	}
	bool caller_cont(uint64_t g, uint32_t pc, uint32_t sp, uint32_t d0) {
		if (stage == NS_C5_RETURN_CALLER_CONT && g == generation &&
		    pc == origin + 0x1fc0u && sp == caller_sp && d0 == payload_d0) return false;
		if (stage != NS_C5_RETURN_HELPER_RTS || g != generation ||
		    origin > 0xffffe03fu || pc != origin + 0x1fc0u || !sp ||
		    helper_sp > 0xfffffffbu || sp != helper_sp + 4u || d0 != payload_d0)
			return refuse();
		caller_sp = sp; stage = NS_C5_RETURN_CALLER_CONT; return true;
	}
};

#endif
