#ifndef NEWSHEEP_VM_PAYLOAD_OUTCOME_STATE_H
#define NEWSHEEP_VM_PAYLOAD_OUTCOME_STATE_H

#include <stdint.h>
#include <string.h>

enum NsVmPayloadOutcomeStage {
	NS_VM_PAYLOAD_IDLE = 0,
	NS_VM_PAYLOAD_INNER_MOVEM,
	NS_VM_PAYLOAD_INNER_UNLK,
	NS_VM_PAYLOAD_INNER_RTS,
	NS_VM_PAYLOAD_INNER_RETURN,
	NS_VM_PAYLOAD_OUTER_MOVEM,
	NS_VM_PAYLOAD_OUTER_UNLK,
	NS_VM_PAYLOAD_OUTER_RTD,
	NS_VM_PAYLOAD_STUB_RTS,
	NS_VM_PAYLOAD_RTS_FRAME,
	NS_VM_PAYLOAD_LOADER_DISPATCH,
	NS_VM_PAYLOAD_LOADER_POP,
	NS_VM_PAYLOAD_VM_CALL,
	NS_VM_PAYLOAD_COMPLETE,
	NS_VM_PAYLOAD_FAILED
};

enum NsVmPayloadRejectReason {
	NS_VM_PAYLOAD_REJECT_NONE = 0,
	NS_VM_PAYLOAD_REJECT_ARM_BOUNDS,
	NS_VM_PAYLOAD_REJECT_ARM_FRAME_A6,
	NS_VM_PAYLOAD_REJECT_ARM_FRAME_ORDER,
	NS_VM_PAYLOAD_REJECT_ARM_INNER_RETURN,
	NS_VM_PAYLOAD_REJECT_ARM_INNER_LINK,
	NS_VM_PAYLOAD_REJECT_ARM_OUTER_RETURN,
	NS_VM_PAYLOAD_REJECT_ARM_STACK_RETURN,
	NS_VM_PAYLOAD_REJECT_ARM_PC,
	NS_VM_PAYLOAD_REJECT_ARM_OPCODE,
	NS_VM_PAYLOAD_REJECT_ARM_D0,
	NS_VM_PAYLOAD_REJECT_ARM_SEMANTIC_STAGE,
	NS_VM_PAYLOAD_REJECT_ARM_SEMANTIC_SUCCESS,
	NS_VM_PAYLOAD_REJECT_ARM_INNER_WORD,
	NS_VM_PAYLOAD_REJECT_ARM_OUTER_WORD,
	NS_VM_PAYLOAD_REJECT_ARM_STUB_WORD,
	NS_VM_PAYLOAD_REJECT_ARM_CONFLICT,
	NS_VM_PAYLOAD_REJECT_STEP_ORDER,
	NS_VM_PAYLOAD_REJECT_STEP_MISMATCH,
	NS_VM_PAYLOAD_REJECT_DISPATCH_MISMATCH,
	NS_VM_PAYLOAD_REJECT_HORIZON,
	NS_VM_PAYLOAD_REJECT_ADAPTER_OVERFLOW,
	NS_VM_PAYLOAD_REJECT_PAYLOAD_EXTENT,
	NS_VM_PAYLOAD_REJECT_PAYLOAD_HASH,
	NS_VM_PAYLOAD_REJECT_ARM_EXTENT,
	NS_VM_PAYLOAD_REJECT_STEP_EXTENT,
	NS_VM_PAYLOAD_REJECT_DISPATCH_EXTENT
};

enum NsVmPayloadRejectDetail {
	NS_VM_PAYLOAD_DETAIL_NONE = 0,
	NS_VM_PAYLOAD_DETAIL_RAW_R24,
	NS_VM_PAYLOAD_DETAIL_OPCODE,
	NS_VM_PAYLOAD_DETAIL_A6,
	NS_VM_PAYLOAD_DETAIL_A7,
	NS_VM_PAYLOAD_DETAIL_WORD2,
	NS_VM_PAYLOAD_DETAIL_WORD4,
	NS_VM_PAYLOAD_DETAIL_STACK_WORD
};

struct NsVmPayloadArmEvidence {
	uint32_t pc, opcode, d0, semantic_state;
	uint32_t payload_mp, payload_a6, frame_a6, saved_a6;
	uint32_t entry_sp, continuation;
	uint32_t inner_return, inner_link, outer_return, stack_return;
	uint16_t inner_words[5];
	uint16_t outer_words[6];
	uint16_t stub_word;
	uint8_t semantic_success;
};

struct NsVmPayloadStep {
	uint32_t canonical_pc, raw_r24, opcode, a6, a7;
	uint32_t word2, word4, stack_word;
};

struct NsVmPayloadDispatch {
	uint32_t site_pc, r1, canonical_pc, d0, a0, frame_word, opcode;
};

struct NsVmPayloadOutcomeState {
	NsVmPayloadOutcomeStage stage;
	uint32_t payload_mp, inner_a6, outer_a6, entry_sp, continuation;
	uint32_t vm_resume, vm_err, vm_attrs;
	uint32_t rejects;
	uint32_t reject_from_stage, reject_reason, reject_observed, reject_expected, reject_detail;
	uint32_t ignored_nonowners, last_nonowner_a6, last_nonowner_bpc;
	NsVmPayloadStep last_step;
	uint8_t last_step_valid, last_step_duplicate_adjacent;
	uint8_t result_seen;

	NsVmPayloadOutcomeState() { reset(); }

	void reset() { memset(this, 0, sizeof(*this)); }

	bool arm(const NsVmPayloadArmEvidence &e)
	{
		static const uint16_t inner[5] = { 0x4cee, 0x1cf8, 0xffca, 0x4e5e, 0x4e75 };
		static const uint16_t outer[6] = { 0x4cee, 0x1cf8, 0xfe9e, 0x4e5e, 0x4e74, 0x0004 };
		/* These are the complete read-only inputs used by the installed ptch/420
		 * +7782 owner check. Keeping them here makes every observer treatment use
		 * the same authority instead of letting a verbose checker mint success. */
		const bool bounded = e.payload_mp && e.payload_mp <= 0xffffffffu - 0x78f8u &&
			e.frame_a6 <= 0xffffffffu - 8u && e.saved_a6 <= 0xffffffffu - 12u &&
			e.entry_sp <= 0xffffffffu - 4u && e.continuation <= 0xffffffffu - 2u;
		if (!bounded) return refuse(NS_VM_PAYLOAD_REJECT_ARM_BOUNDS, 0, 1);
		if (e.frame_a6 != e.payload_a6)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_FRAME_A6,
			              e.frame_a6, e.payload_a6);
		if (e.frame_a6 < 0x1000u || e.frame_a6 >= e.entry_sp ||
		    e.saved_a6 + 12u != e.entry_sp)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_FRAME_ORDER,
			              e.saved_a6 + 12u, e.entry_sp);
		if (e.inner_return != e.payload_mp + 0x6d8cu)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_INNER_RETURN,
			              e.inner_return, e.payload_mp + 0x6d8cu);
		if (e.inner_link != e.frame_a6 + 4u)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_INNER_LINK,
			              e.inner_link, e.frame_a6 + 4u);
		if (e.outer_return != e.payload_mp + 6u)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_OUTER_RETURN,
			              e.outer_return, e.payload_mp + 6u);
		if (e.stack_return != e.continuation)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_STACK_RETURN,
			              e.stack_return, e.continuation);
		if (e.pc != e.payload_mp + 0x7782u)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_PC, e.pc,
			              e.payload_mp + 0x7782u);
		if (e.opcode != 0x3c00u)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_OPCODE, e.opcode, 0x3c00u);
		if (e.d0 != 0)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_D0, e.d0, 0);
		if (e.semantic_state != 7u)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_SEMANTIC_STAGE,
			              e.semantic_state, 7u);
		if (!e.semantic_success)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_SEMANTIC_SUCCESS, 0, 1);
		for (unsigned i = 0; i < 5u; ++i)
			if (e.inner_words[i] != inner[i])
				return refuse(NS_VM_PAYLOAD_REJECT_ARM_INNER_WORD,
				              e.inner_words[i], inner[i], i);
		for (unsigned i = 0; i < 6u; ++i)
			if (e.outer_words[i] != outer[i])
				return refuse(NS_VM_PAYLOAD_REJECT_ARM_OUTER_WORD,
				              e.outer_words[i], outer[i], i);
		if (e.stub_word != 0x4e75u)
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_STUB_WORD,
			              e.stub_word, 0x4e75u);
		/* A native handler may expose +7782 repeatedly before retiring it. An
		 * identical owner is one observation, not reentrancy or a new generation. */
		if (stage != NS_VM_PAYLOAD_IDLE) {
			if (stage != NS_VM_PAYLOAD_FAILED && payload_mp == e.payload_mp &&
			    inner_a6 == e.frame_a6 && outer_a6 == e.saved_a6 &&
			    entry_sp == e.entry_sp && continuation == e.continuation)
				return true;
			return refuse(NS_VM_PAYLOAD_REJECT_ARM_CONFLICT,
			              (uint32_t)stage, NS_VM_PAYLOAD_IDLE);
		}
		payload_mp = e.payload_mp; inner_a6 = e.frame_a6; outer_a6 = e.saved_a6;
		entry_sp = e.entry_sp; continuation = e.continuation;
		stage = NS_VM_PAYLOAD_INNER_MOVEM;
		return true;
	}

	bool step(const NsVmPayloadStep &e)
	{
		if (stage == NS_VM_PAYLOAD_FAILED || stage == NS_VM_PAYLOAD_IDLE ||
		    stage >= NS_VM_PAYLOAD_RTS_FRAME) return false;
		/* Cached block and per-instruction seams may expose the same completed
		 * instruction. A byte-for-byte semantic tuple remains idempotent only while
		 * the raw 68k-PC stream is adjacent; observing any other raw PC closes that
		 * allowance, so a later return is an owned out-of-order contradiction. */
		if (last_step_valid && last_step_duplicate_adjacent &&
		    same_step(last_step, e)) {
			return true;
		}
		const uint32_t off = e.canonical_pc - payload_mp;
		const uint32_t raw = e.raw_r24 - payload_mp;
		const bool owned = off == 0x78f0u || off == 0x78f6u ||
			off == 0x78f8u || off == 0x6d8cu || off == 0x6db0u ||
			off == 0x6db6u || off == 0x6db8u || off == 6u;
		bool match = false, relevant = false;
		switch (stage) {
		case NS_VM_PAYLOAD_INNER_MOVEM:
			relevant = off == 0x78f0u;
			match = relevant && raw == 0x78f2u && e.opcode == 0x4ceeu &&
				e.word2 == 0x1cf8u && e.word4 == 0xffcau && e.a6 == inner_a6 &&
				e.stack_word == outer_a6; break;
		case NS_VM_PAYLOAD_INNER_UNLK:
			relevant = off == 0x78f6u;
			match = relevant && raw == 0x78f8u && e.opcode == 0x4e5eu && e.a6 == inner_a6; break;
		case NS_VM_PAYLOAD_INNER_RTS:
			relevant = off == 0x78f8u;
			match = relevant && raw == 0x78fau && e.opcode == 0x4e75u &&
				e.a6 == outer_a6 && e.a7 == inner_a6 + 4u &&
				e.stack_word == payload_mp + 0x6d8cu; break;
		case NS_VM_PAYLOAD_INNER_RETURN:
			relevant = off == 0x6d8cu;
			match = relevant && raw == 0x6d8eu && e.opcode == 0x3e00u &&
				e.a6 == outer_a6 && e.a7 == inner_a6 + 8u; break;
		case NS_VM_PAYLOAD_OUTER_MOVEM:
			relevant = off == 0x6db0u;
			match = relevant && raw == 0x6db2u && e.opcode == 0x4ceeu &&
				e.word2 == 0x1cf8u && e.word4 == 0xfe9eu && e.a6 == outer_a6 &&
				outer_a6 + 12u == entry_sp && e.stack_word == continuation; break;
		case NS_VM_PAYLOAD_OUTER_UNLK:
			relevant = off == 0x6db6u;
			match = relevant && raw == 0x6db8u && e.opcode == 0x4e5eu && e.a6 == outer_a6; break;
		case NS_VM_PAYLOAD_OUTER_RTD:
			relevant = off == 0x6db8u;
			match = relevant && raw == 0x6dbau && e.opcode == 0x4e74u &&
				e.word2 == 4u && e.a7 == outer_a6 + 4u && e.stack_word == payload_mp + 6u; break;
		case NS_VM_PAYLOAD_STUB_RTS:
			relevant = off == 6u;
			match = relevant && raw == 8u && e.opcode == 0x4e75u &&
				e.a7 == entry_sp && e.stack_word == continuation; break;
		default: return false;
		}
		if (owned && !relevant)
			return refuse(NS_VM_PAYLOAD_REJECT_STEP_ORDER, off,
			              (uint32_t)stage);
		if (relevant && !match)
			return refuse_step_mismatch(e);
		if (!match) return false;
		last_step = e; last_step_valid = 1; last_step_duplicate_adjacent = 1;
		stage = (NsVmPayloadOutcomeStage)((unsigned)stage + 1u);
		return true;
	}

	bool dispatch(const NsVmPayloadDispatch &e)
	{
		if (stage == NS_VM_PAYLOAD_FAILED || stage < NS_VM_PAYLOAD_RTS_FRAME)
			return false;
		if (stage == NS_VM_PAYLOAD_RTS_FRAME) {
			const bool native_pop_window = e.site_pc >= 0x68067da0u &&
				e.site_pc <= 0x68067db8u && (e.site_pc & 3u) == 0;
			const bool midpoint = e.site_pc == 0x680a73a8u ||
				e.site_pc == 0x680a73acu || native_pop_window;
			if (!midpoint) return false;
			if (e.r1 != entry_sp || e.frame_word != continuation ||
			    e.canonical_pc != continuation) return refuse();
			/* A pop-window observation already contains the canonical dispatch
			 * evidence. Do not let a duplicate da0 tuple satisfy two stages. */
			stage = native_pop_window ? NS_VM_PAYLOAD_LOADER_POP :
				NS_VM_PAYLOAD_LOADER_DISPATCH;
			return true;
		}
		if (stage == NS_VM_PAYLOAD_LOADER_DISPATCH) {
			/* Earlier midpoint variants still expose the canonical continuation at
			 * loop top. A late 67db8 midpoint may proceed directly to the pop seam. */
			if (e.site_pc == 0x68067dbcu) {
				if (e.r1 != entry_sp + 4u || e.canonical_pc != continuation) return refuse();
				stage = NS_VM_PAYLOAD_VM_CALL; return true;
			}
			if (e.site_pc != 0x68067da0u) return false;
			if (e.canonical_pc != continuation) return refuse();
			stage = NS_VM_PAYLOAD_LOADER_POP; return true;
		}
		if (stage == NS_VM_PAYLOAD_LOADER_POP) {
			if (e.site_pc != 0x68067dbcu) return false;
			if (e.r1 != entry_sp + 4u || e.canonical_pc != continuation) return refuse();
			stage = NS_VM_PAYLOAD_VM_CALL; return true;
		}
		if (stage == NS_VM_PAYLOAD_VM_CALL) {
			if (e.site_pc != 0x68067da0u || e.opcode != 0xa1adu ||
			    e.d0 != 0x766d2020u) return false;
			if (entry_sp > 0xfffffffbu || e.r1 != entry_sp + 4u) return refuse();
			if (e.canonical_pc > 0xfffffffdu) return refuse();
			vm_resume = e.canonical_pc + 2u; stage = NS_VM_PAYLOAD_COMPLETE; return true;
		}
		if (stage == NS_VM_PAYLOAD_COMPLETE && vm_resume && !result_seen &&
		    e.site_pc == 0x68067da0u && e.canonical_pc == vm_resume) {
			if (entry_sp > 0xfffffffbu || e.r1 != entry_sp + 4u) return refuse();
			vm_err = e.d0 & 0xffffu; vm_attrs = e.a0; vm_resume = 0;
			result_seen = 1; return true;
		}
		return false;
	}

	bool payload_returned() const { return stage >= NS_VM_PAYLOAD_VM_CALL && stage != NS_VM_PAYLOAD_FAILED; }
	bool vm_result_seen() const { return result_seen != 0; }
	void observe_raw(uint32_t raw_r24)
	{
		if (last_step_valid && raw_r24 != last_step.raw_r24)
			last_step_duplicate_adjacent = 0;
	}
	void ignore_nonowner(uint32_t frame_a6, uint32_t bpc)
	{
		++ignored_nonowners; last_nonowner_a6 = frame_a6; last_nonowner_bpc = bpc;
	}
	bool fail(uint32_t reason, uint32_t observed = 0,
	          uint32_t expected = 0, uint32_t detail = 0)
	{
		return refuse(reason, observed, expected, detail);
	}
	bool expire() { return stage == NS_VM_PAYLOAD_FAILED ? false :
		refuse(NS_VM_PAYLOAD_REJECT_HORIZON, 0, 0); }

private:
	bool step_field(uint32_t observed, uint32_t expected, uint32_t detail)
	{
		if (observed == expected) return false;
		refuse(NS_VM_PAYLOAD_REJECT_STEP_MISMATCH,
		       observed, expected, detail);
		return true;
	}

	bool refuse_step_mismatch(const NsVmPayloadStep &e)
	{
#define NS_VM_STEP_FIELD(field, expected, detail) \
		do { if (step_field(e.field, (expected), (detail))) return false; } while (0)
		switch (stage) {
		case NS_VM_PAYLOAD_INNER_MOVEM:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 0x78f2u, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x4ceeu, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(word2, 0x1cf8u, NS_VM_PAYLOAD_DETAIL_WORD2);
			NS_VM_STEP_FIELD(word4, 0xffcau, NS_VM_PAYLOAD_DETAIL_WORD4);
			NS_VM_STEP_FIELD(a6, inner_a6, NS_VM_PAYLOAD_DETAIL_A6);
			NS_VM_STEP_FIELD(stack_word, outer_a6, NS_VM_PAYLOAD_DETAIL_STACK_WORD); break;
		case NS_VM_PAYLOAD_INNER_UNLK:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 0x78f8u, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x4e5eu, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(a6, inner_a6, NS_VM_PAYLOAD_DETAIL_A6); break;
		case NS_VM_PAYLOAD_INNER_RTS:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 0x78fau, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x4e75u, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(a6, outer_a6, NS_VM_PAYLOAD_DETAIL_A6);
			NS_VM_STEP_FIELD(a7, inner_a6 + 4u, NS_VM_PAYLOAD_DETAIL_A7);
			NS_VM_STEP_FIELD(stack_word, payload_mp + 0x6d8cu, NS_VM_PAYLOAD_DETAIL_STACK_WORD); break;
		case NS_VM_PAYLOAD_INNER_RETURN:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 0x6d8eu, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x3e00u, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(a6, outer_a6, NS_VM_PAYLOAD_DETAIL_A6);
			NS_VM_STEP_FIELD(a7, inner_a6 + 8u, NS_VM_PAYLOAD_DETAIL_A7); break;
		case NS_VM_PAYLOAD_OUTER_MOVEM:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 0x6db2u, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x4ceeu, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(word2, 0x1cf8u, NS_VM_PAYLOAD_DETAIL_WORD2);
			NS_VM_STEP_FIELD(word4, 0xfe9eu, NS_VM_PAYLOAD_DETAIL_WORD4);
			NS_VM_STEP_FIELD(a6, outer_a6, NS_VM_PAYLOAD_DETAIL_A6);
			NS_VM_STEP_FIELD(stack_word, continuation, NS_VM_PAYLOAD_DETAIL_STACK_WORD); break;
		case NS_VM_PAYLOAD_OUTER_UNLK:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 0x6db8u, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x4e5eu, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(a6, outer_a6, NS_VM_PAYLOAD_DETAIL_A6); break;
		case NS_VM_PAYLOAD_OUTER_RTD:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 0x6dbau, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x4e74u, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(word2, 4u, NS_VM_PAYLOAD_DETAIL_WORD2);
			NS_VM_STEP_FIELD(a7, outer_a6 + 4u, NS_VM_PAYLOAD_DETAIL_A7);
			NS_VM_STEP_FIELD(stack_word, payload_mp + 6u, NS_VM_PAYLOAD_DETAIL_STACK_WORD); break;
		case NS_VM_PAYLOAD_STUB_RTS:
			NS_VM_STEP_FIELD(raw_r24, payload_mp + 8u, NS_VM_PAYLOAD_DETAIL_RAW_R24);
			NS_VM_STEP_FIELD(opcode, 0x4e75u, NS_VM_PAYLOAD_DETAIL_OPCODE);
			NS_VM_STEP_FIELD(a7, entry_sp, NS_VM_PAYLOAD_DETAIL_A7);
			NS_VM_STEP_FIELD(stack_word, continuation, NS_VM_PAYLOAD_DETAIL_STACK_WORD); break;
		default: break;
		}
#undef NS_VM_STEP_FIELD
		return refuse(NS_VM_PAYLOAD_REJECT_STEP_MISMATCH,
		              e.canonical_pc - payload_mp, (uint32_t)stage,
		              NS_VM_PAYLOAD_DETAIL_NONE);
	}

	static bool same_step(const NsVmPayloadStep &a, const NsVmPayloadStep &b)
	{
		return a.canonical_pc == b.canonical_pc && a.raw_r24 == b.raw_r24 &&
		       a.opcode == b.opcode && a.a6 == b.a6 && a.a7 == b.a7 &&
		       a.word2 == b.word2 && a.word4 == b.word4 &&
		       a.stack_word == b.stack_word;
	}

	bool refuse(uint32_t reason = NS_VM_PAYLOAD_REJECT_DISPATCH_MISMATCH,
	            uint32_t observed = 0, uint32_t expected = 0,
	            uint32_t detail = 0)
	{
		++rejects; reject_from_stage = (uint32_t)stage;
		reject_reason = reason; reject_observed = observed;
		reject_expected = expected; reject_detail = detail;
		stage = NS_VM_PAYLOAD_FAILED; return false;
	}
};

#endif
