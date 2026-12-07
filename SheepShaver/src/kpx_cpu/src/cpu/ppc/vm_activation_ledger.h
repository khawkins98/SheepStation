#ifndef NEWSHEEP_VM_ACTIVATION_LEDGER_H
#define NEWSHEEP_VM_ACTIVATION_LEDGER_H

#include <stdint.h>

enum NsVmActivationEdge {
	NS_VM_ACT_START_ENTRY = 1,
	NS_VM_ACT_CAPABILITY_RESULT,
	NS_VM_ACT_VMGLOBALS_POSTSTORE,
	NS_VM_ACT_DISPATCH_ENTRY,
	NS_VM_ACT_DISPATCH_CONTINUATION,
	NS_VM_ACT_SHADOW_RECEIPT,
	NS_VM_ACT_START_EPILOGUE,
	NS_VM_ACT_CALLER_CONTINUATION,
	NS_VM_ACT_FIRST_POSTRETURN_FETCH
};

struct NsVmActivationRow {
	uint8_t edge, selector;
	uint16_t depth;
	uint32_t pc, sp, value0, value1;
};

struct NsVmActivationLedger {
	static const unsigned kCapacity = 48;
	NsVmActivationRow rows[kCapacity];
	unsigned count, dropped, liveness, ownership_mismatch, depth_mismatch;
	unsigned dispatch_depth;
	uint32_t generation, start_sp, caller_pc;
	uint32_t dispatch_sp, dispatch_continuation;
	uint32_t dispatch_token, consumed_dispatch_token, dispatch_generation;
	unsigned dispatch_landmark_index;
	bool active, dispatch_seen, dispatch_completed;
	bool epilogue_seen, continuation_seen, failed_closed;
	bool final_fork_pending, final_fork_completed, final_fork_success;
	bool final_fork_failed;
	uint32_t final_fork_r9, final_fork_r6, final_fork_cr0, final_fork_r3;

	/* v02.27 decoded-image word at static 50318640, relocated to 00f18640.
	 * A live word cannot authenticate itself: a stable corrupt copy would pass. */
	static const uint32_t kV0227DispatchEntryPc = 0x00f18640u;
	static const uint32_t kV0227DispatchEntryOpcode = 0x7d084378u;
	static const uint32_t kV0227DispatchContinuation = 0x6806da60u;
	static const uint32_t kV0227DispatchContinuationOpcode = 0x2c03ffffu;
	static const uint32_t kV0227FinalForkPc = 0x00f18a74u;
	static const uint32_t kV0227FinalForkOpcode = 0x408201bcu;
	static const uint32_t kV0227FinalForkSuccessPc = 0x00f18a78u;
	static const uint32_t kV0227FinalForkSuccessOpcode = 0x908106a8u;
	static const uint32_t kV0227FinalForkErrorPc = 0x00f18c30u;
	static const uint32_t kV0227FinalForkErrorOpcode = 0x80e106acu;
	static const unsigned kDispatchLandmarkCount = 6;
	static uint32_t DispatchLandmarkPc(unsigned i) {
		static const uint32_t words[kDispatchLandmarkCount] = {
			0x00f18c28u, 0x00f18c2cu, 0x00f187bcu, 0x00f187c0u,
			0x00f187c8u, 0x00f18800u
		};
		return i < kDispatchLandmarkCount ? words[i] : 0;
	}
	static uint32_t DispatchLandmarkOpcode(unsigned i) {
		static const uint32_t words[kDispatchLandmarkCount] = {
			0x4800acf5u, 0x4bfffb90u, 0x38600000u, 0x48000008u,
			0x7d1042a6u, 0x4bffa4b0u
		};
		return i < kDispatchLandmarkCount ? words[i] : 0;
	}

	void reset() { *this = NsVmActivationLedger(); }
	bool pollable(uint32_t owner_token) const {
		return owner_token != 0 && owner_token == dispatch_token &&
		       dispatch_generation == generation && active && !failed_closed;
	}
	uint32_t expected_dispatch_pc(uint32_t owner_token) const {
		if (!pollable(owner_token)) return 0;
		if (dispatch_depth == 0) return kV0227DispatchEntryPc;
		if (dispatch_landmark_index < kDispatchLandmarkCount)
			return DispatchLandmarkPc(dispatch_landmark_index);
		return dispatch_continuation;
	}
	bool dispatch_block_needs_exact(uint32_t owner_token, uint32_t start,
	                                unsigned instruction_count) const {
		if (!pollable(owner_token) || instruction_count == 0) return false;
		const uint64_t end = (uint64_t)start + (uint64_t)instruction_count * 4u;
		const uint32_t expected = expected_dispatch_pc(owner_token);
		if (expected >= start && (uint64_t)expected < end) return true;
		/* Decode-cache parity needs the same narrow, dynamic fork seam as the
		 * JIT leaders. Open only the current branch or its two possible exact
		 * successors; this is not permission to instruction-step the NK range. */
		if (final_fork_completed || final_fork_failed) return false;
		if (!final_fork_pending) {
			return dispatch_seen && dispatch_depth == 1 &&
			       dispatch_landmark_index == 0 &&
			       kV0227FinalForkPc >= start &&
			       (uint64_t)kV0227FinalForkPc < end;
		}
		return (kV0227FinalForkSuccessPc >= start &&
		        (uint64_t)kV0227FinalForkSuccessPc < end) ||
		       (kV0227FinalForkErrorPc >= start &&
		        (uint64_t)kV0227FinalForkErrorPc < end);
	}
	bool final_fork_needs_exact(uint32_t owner_token, uint32_t pc) const {
		if (!pollable(owner_token) || final_fork_completed || final_fork_failed)
			return false;
		if (final_fork_pending)
			return pc == kV0227FinalForkSuccessPc || pc == kV0227FinalForkErrorPc;
		return dispatch_seen && dispatch_depth == 1 && dispatch_landmark_index == 0 &&
		       pc == kV0227FinalForkPc;
	}

	bool final_fork_begin(uint32_t owner_token, uint32_t pc, uint32_t opcode,
	                      uint32_t r9, uint32_t r6, uint32_t cr0, uint32_t r3) {
		if (final_fork_pending || final_fork_completed || final_fork_failed)
			return false; /* duplicate or stale cross-route delivery is inert */
		if (!pollable(owner_token) || !dispatch_seen || dispatch_depth != 1 ||
		    dispatch_landmark_index != 0 || pc != kV0227FinalForkPc ||
		    opcode != kV0227FinalForkOpcode) {
			final_fork_failed = true; return false;
		}
		final_fork_pending = true;
		final_fork_r9 = r9; final_fork_r6 = r6;
		final_fork_cr0 = cr0; final_fork_r3 = r3;
		return true;
	}

	bool final_fork_resolve(uint32_t owner_token, uint32_t pc, uint32_t opcode) {
		if (final_fork_completed || final_fork_failed)
			return false; /* duplicate or stale cross-route delivery is inert */
		if (!final_fork_pending)
			return false;
		const bool success = pc == kV0227FinalForkSuccessPc &&
		                     opcode == kV0227FinalForkSuccessOpcode;
		const bool error = pc == kV0227FinalForkErrorPc &&
		                   opcode == kV0227FinalForkErrorOpcode;
		if (!pollable(owner_token) || (!success && !error)) {
			final_fork_pending = false; final_fork_failed = true; return false;
		}
		final_fork_pending = false; final_fork_completed = true;
		final_fork_success = success;
		return true;
	}

	bool bind_dispatch_owner(uint32_t owner_token, uint32_t owner_generation) {
		if (failed_closed) return false;
		++liveness;
		if (!active || owner_token == 0 || owner_generation != generation ||
		    dispatch_token != 0 || owner_token == consumed_dispatch_token) {
			++ownership_mismatch; failed_closed = true; return false;
		}
		dispatch_token = owner_token;
		dispatch_generation = owner_generation;
		return true;
	}

	bool start(uint32_t pc, uint32_t sp, uint32_t caller) {
		if (failed_closed) return false;
		++liveness;
		if (active) { ++ownership_mismatch; failed_closed = true; return false; }
		active = true; ++generation; start_sp = sp; caller_pc = caller;
		return append(NS_VM_ACT_START_ENTRY, 0xff, pc, sp, caller, generation);
	}

	bool edge(NsVmActivationEdge kind, uint32_t pc, uint32_t sp,
	          uint32_t value0 = 0, uint32_t value1 = 0) {
		if (failed_closed) return false;
		++liveness;
		if (!active || failed_closed) { ++ownership_mismatch; failed_closed = true; return false; }
		if (kind == NS_VM_ACT_START_EPILOGUE) epilogue_seen = true;
		if (kind == NS_VM_ACT_CALLER_CONTINUATION) {
			if (!epilogue_seen || pc != caller_pc || dispatch_depth) {
				++ownership_mismatch; failed_closed = true; return false;
			}
			continuation_seen = true;
		}
		if (kind == NS_VM_ACT_FIRST_POSTRETURN_FETCH) {
			if (!continuation_seen) { ++ownership_mismatch; failed_closed = true; return false; }
			active = false;
		}
		return append(kind, 0xff, pc, sp, value0, value1);
	}

	bool dispatch_entry(uint32_t owner_token, uint8_t selector, uint32_t pc,
	                    uint32_t live_opcode, uint32_t authenticated_entry_opcode,
	                    uint32_t sp, uint32_t saved_continuation,
	                    uint32_t typed_arg, uint32_t arg1) {
		/* This ledger owns one authenticated selector-0 FE06 wrapper, not a
		 * generic nested VMDispatch stack. Numeric PCs cannot mint `owned`; the
		 * caller must carry authority from the content-authenticated wrapper. */
		if (failed_closed) return false;
		++liveness;
		if (owner_token == 0 || owner_token != dispatch_token ||
		    dispatch_generation != generation ||
		    !active || selector != 0 ||
		    dispatch_seen || dispatch_completed || dispatch_depth != 0 ||
		    pc != kV0227DispatchEntryPc ||
		    live_opcode != authenticated_entry_opcode ||
		    authenticated_entry_opcode != kV0227DispatchEntryOpcode ||
		    saved_continuation != kV0227DispatchContinuation) {
			++depth_mismatch; failed_closed = true; return false;
		}
		++dispatch_depth;
		dispatch_seen = true;
		dispatch_sp = sp;
		dispatch_continuation = saved_continuation;
		return append(NS_VM_ACT_DISPATCH_ENTRY, selector, pc, sp, typed_arg, arg1);
	}

	bool dispatch_landmark(uint32_t owner_token, uint32_t pc, uint32_t opcode) {
		if (failed_closed) return false;
		++liveness;
		if (owner_token == 0 || owner_token != dispatch_token || !active ||
		    dispatch_generation != generation || dispatch_depth != 1 ||
		    dispatch_landmark_index >= kDispatchLandmarkCount ||
		    pc != DispatchLandmarkPc(dispatch_landmark_index) ||
		    opcode != DispatchLandmarkOpcode(dispatch_landmark_index)) {
			++depth_mismatch; failed_closed = true; return false;
		}
		++dispatch_landmark_index;
		return true;
	}

	bool dispatch_retire(uint32_t owner_token, uint32_t pc, uint32_t sp,
	                     uint32_t live_opcode, uint32_t result) {
		if (failed_closed) return false;
		++liveness;
		if (owner_token == 0 || owner_token != dispatch_token || !active ||
		    dispatch_generation != generation || dispatch_depth != 1 ||
		    dispatch_landmark_index != kDispatchLandmarkCount ||
		    pc != dispatch_continuation ||
		    live_opcode != kV0227DispatchContinuationOpcode) {
			++depth_mismatch; failed_closed = true; return false;
		}
		dispatch_depth = 0;
		dispatch_completed = true;
		consumed_dispatch_token = dispatch_token;
		dispatch_token = 0;
		return append_at_depth(NS_VM_ACT_DISPATCH_CONTINUATION, 0, 1,
		                       pc, sp, result, consumed_dispatch_token);
	}

private:
	bool append(NsVmActivationEdge edge, uint8_t selector, uint32_t pc,
	            uint32_t sp, uint32_t value0, uint32_t value1) {
		return append_at_depth(edge, selector, dispatch_depth, pc, sp, value0, value1);
	}
	bool append_at_depth(NsVmActivationEdge edge, uint8_t selector, unsigned depth,
	                     uint32_t pc, uint32_t sp, uint32_t value0, uint32_t value1) {
		if (count >= kCapacity) { ++dropped; failed_closed = true; return false; }
		rows[count++] = {(uint8_t)edge, selector, (uint16_t)depth, pc, sp, value0, value1};
		return true;
	}
};

#endif
