#include <assert.h>
#include <stdio.h>

#include "Unix/vm_payload_outcome_state.h"

static NsVmPayloadArmEvidence arm_evidence()
{
	NsVmPayloadArmEvidence e = {};
	e.payload_mp = 0x002c0000u; e.pc = e.payload_mp + 0x7782u;
	e.opcode = 0x3c00u; e.semantic_state = 7; e.semantic_success = 1;
	e.frame_a6 = e.payload_a6 = 0x07e11000u; e.saved_a6 = 0x07e11382u;
	e.entry_sp = 0x07e1138eu; e.continuation = 0x002d2820u;
	e.inner_return = e.payload_mp + 0x6d8cu; e.inner_link = e.frame_a6 + 4u;
	e.outer_return = e.payload_mp + 6u; e.stack_return = e.continuation;
	const uint16_t inner[] = { 0x4cee, 0x1cf8, 0xffca, 0x4e5e, 0x4e75 };
	const uint16_t outer[] = { 0x4cee, 0x1cf8, 0xfe9e, 0x4e5e, 0x4e74, 0x0004 };
	memcpy(e.inner_words, inner, sizeof(inner)); memcpy(e.outer_words, outer, sizeof(outer));
	e.stub_word = 0x4e75u; return e;
}

static NsVmPayloadStep step(uint32_t mp, uint32_t off, uint32_t raw,
	uint32_t op, uint32_t a6, uint32_t a7, uint32_t w2 = 0,
	uint32_t w4 = 0, uint32_t stack = 0)
{
	NsVmPayloadStep e = { mp + off, mp + raw, op, a6, a7, w2, w4, stack };
	return e;
}

static NsVmPayloadStep valid_step(NsVmPayloadOutcomeStage stage,
	const NsVmPayloadArmEvidence &a)
{
	switch (stage) {
	case NS_VM_PAYLOAD_INNER_MOVEM:
		return step(a.payload_mp, 0x78f0, 0x78f2, 0x4cee, a.frame_a6, 0,
		            0x1cf8, 0xffca, a.saved_a6);
	case NS_VM_PAYLOAD_INNER_UNLK:
		return step(a.payload_mp, 0x78f6, 0x78f8, 0x4e5e, a.frame_a6, 0);
	case NS_VM_PAYLOAD_INNER_RTS:
		return step(a.payload_mp, 0x78f8, 0x78fa, 0x4e75, a.saved_a6,
		            a.frame_a6 + 4, 0, 0, a.payload_mp + 0x6d8c);
	case NS_VM_PAYLOAD_INNER_RETURN:
		return step(a.payload_mp, 0x6d8c, 0x6d8e, 0x3e00, a.saved_a6,
		            a.frame_a6 + 8);
	case NS_VM_PAYLOAD_OUTER_MOVEM:
		return step(a.payload_mp, 0x6db0, 0x6db2, 0x4cee, a.saved_a6, 0,
		            0x1cf8, 0xfe9e, a.continuation);
	case NS_VM_PAYLOAD_OUTER_UNLK:
		return step(a.payload_mp, 0x6db6, 0x6db8, 0x4e5e, a.saved_a6, 0);
	case NS_VM_PAYLOAD_OUTER_RTD:
		return step(a.payload_mp, 0x6db8, 0x6dba, 0x4e74, 0,
		            a.saved_a6 + 4, 4, 0, a.payload_mp + 6);
	case NS_VM_PAYLOAD_STUB_RTS:
		return step(a.payload_mp, 6, 8, 0x4e75, 0, a.entry_sp,
		            0, 0, a.continuation);
	default: assert(false); return NsVmPayloadStep();
	}
}

static void advance_to(NsVmPayloadOutcomeState &s,
	const NsVmPayloadArmEvidence &a, NsVmPayloadOutcomeStage target)
{
	assert(s.arm(a));
	while (s.stage < target) {
		const NsVmPayloadStep e = valid_step(s.stage, a);
		s.observe_raw(e.raw_r24);
		assert(s.step(e));
	}
}

static void complete_epilogue(NsVmPayloadOutcomeState &s, const NsVmPayloadArmEvidence &a)
{
	assert(s.step(step(a.payload_mp, 0x78f0, 0x78f2, 0x4cee, a.frame_a6, 0,
	                         0x1cf8, 0xffca, a.saved_a6)));
	assert(s.step(step(a.payload_mp, 0x78f6, 0x78f8, 0x4e5e, a.frame_a6, 0)));
	assert(s.step(step(a.payload_mp, 0x78f8, 0x78fa, 0x4e75, a.saved_a6,
	                         a.frame_a6 + 4, 0, 0, a.payload_mp + 0x6d8c)));
	assert(s.step(step(a.payload_mp, 0x6d8c, 0x6d8e, 0x3e00, a.saved_a6,
	                         a.frame_a6 + 8)));
	assert(s.step(step(a.payload_mp, 0x6db0, 0x6db2, 0x4cee, a.saved_a6, 0,
	                         0x1cf8, 0xfe9e, a.continuation)));
	assert(s.step(step(a.payload_mp, 0x6db6, 0x6db8, 0x4e5e, a.saved_a6, 0)));
	assert(s.step(step(a.payload_mp, 0x6db8, 0x6dba, 0x4e74, 0,
	                         a.saved_a6 + 4, 4, 0, a.payload_mp + 6)));
	assert(s.step(step(a.payload_mp, 6, 8, 0x4e75, 0, a.entry_sp,
	                         0, 0, a.continuation)));
}

static void complete_outcome(NsVmPayloadOutcomeState &s, const NsVmPayloadArmEvidence &a)
{
	assert(s.arm(a)); assert(s.arm(a)); complete_epilogue(s, a);
	assert(s.dispatch({0x680a73a8u, a.entry_sp, a.continuation, 0, 0, a.continuation, 0}));
	assert(s.dispatch({0x68067da0u, a.entry_sp, a.continuation, 0, 0, 0, 0}));
	assert(s.dispatch({0x68067dbcu, a.entry_sp + 4, a.continuation, 0, 0, 0, 0}));
	assert(s.dispatch({0x68067da0u, a.entry_sp + 4, 0x1000, 0x766d2020u, 0, 0, 0xa1adu}));
	assert(s.dispatch({0x68067da0u, a.entry_sp + 4, 0x1002, 0, 0x3f, 0, 0}));
}

static void complete_late_midpoint(NsVmPayloadOutcomeState &s,
	const NsVmPayloadArmEvidence &a)
{
	assert(s.arm(a)); complete_epilogue(s, a);
	assert(s.dispatch({0x68067db8u, a.entry_sp, a.continuation, 0, 0, a.continuation, 0}));
	assert(s.dispatch({0x68067dbcu, a.entry_sp + 4, a.continuation, 0, 0, 0, 0}));
	/* The integration adapter supplies canonical_pc = raw r24 - 2. */
	const uint32_t raw_a1ad_r24 = 0x1002u;
	assert(s.dispatch({0x68067da0u, a.entry_sp + 4, raw_a1ad_r24 - 2u,
	                   0x766d2020u, 0, 0, 0xa1adu}));
	assert(s.dispatch({0x68067da0u, a.entry_sp + 4, raw_a1ad_r24,
	                   0, 0x3f, 0, 0}));
}

int main()
{
	const NsVmPayloadArmEvidence a = arm_evidence();
	NsVmPayloadOutcomeState admission;
	admission.ignore_nonowner(a.frame_a6 - 0x3eu, 0x680688d8u);
	assert(admission.stage == NS_VM_PAYLOAD_IDLE && admission.rejects == 0);
	assert(admission.ignored_nonowners == 1);
	assert(admission.last_nonowner_a6 == a.frame_a6 - 0x3eu);
	assert(admission.last_nonowner_bpc == 0x680688d8u);
	NsVmPayloadOutcomeState read_failure;
	assert(!read_failure.fail(NS_VM_PAYLOAD_REJECT_ARM_EXTENT,
	                          a.frame_a6, 12u));
	assert(read_failure.reject_reason == NS_VM_PAYLOAD_REJECT_ARM_EXTENT);
	assert(read_failure.reject_reason != NS_VM_PAYLOAD_REJECT_HORIZON);
	assert(read_failure.reject_from_stage == NS_VM_PAYLOAD_IDLE);
	assert(admission.arm(a));
	assert(admission.reject_reason == NS_VM_PAYLOAD_REJECT_NONE);
	NsVmPayloadOutcomeState full, reduced;
	complete_outcome(full, a); complete_outcome(reduced, a);
	assert(full.payload_returned() && reduced.payload_returned());
	assert(full.vm_result_seen() && reduced.vm_result_seen());
	assert(full.vm_err == reduced.vm_err && full.vm_attrs == reduced.vm_attrs &&
	       full.vm_attrs == 0x3f);
	NsVmPayloadOutcomeState late;
	complete_late_midpoint(late, a);
	assert(late.vm_result_seen() && late.vm_attrs == 0x3f);
	NsVmPayloadOutcomeState duplicate;
	assert(duplicate.arm(a)); complete_epilogue(duplicate, a);
	assert(duplicate.dispatch({0x68067da0u, a.entry_sp, a.continuation,
	                           0, 0, a.continuation, 0}));
	assert(duplicate.stage == NS_VM_PAYLOAD_LOADER_POP);
	assert(!duplicate.dispatch({0x68067da0u, a.entry_sp, a.continuation,
	                            0, 0, a.continuation, 0}));
	assert(duplicate.stage == NS_VM_PAYLOAD_LOADER_POP);
	NsVmPayloadOutcomeState vm_wrap;
	assert(vm_wrap.arm(a)); complete_epilogue(vm_wrap, a);
	assert(vm_wrap.dispatch({0x68067db8u, a.entry_sp, a.continuation,
	                         0, 0, a.continuation, 0}));
	assert(vm_wrap.dispatch({0x68067dbcu, a.entry_sp + 4, a.continuation,
	                         0, 0, 0, 0}));
	assert(!vm_wrap.dispatch({0x68067da0u, a.entry_sp + 4, 0xffffffffu,
	                          0x766d2020u, 0, 0, 0xa1adu}));
	assert(vm_wrap.stage == NS_VM_PAYLOAD_FAILED);
	NsVmPayloadOutcomeState wrong_call_sp;
	assert(wrong_call_sp.arm(a)); complete_epilogue(wrong_call_sp, a);
	assert(wrong_call_sp.dispatch({0x68067db8u, a.entry_sp, a.continuation,
	                              0, 0, a.continuation, 0}));
	assert(wrong_call_sp.dispatch({0x68067dbcu, a.entry_sp + 4,
	                              a.continuation, 0, 0, 0, 0}));
	assert(!wrong_call_sp.dispatch({0x68067da0u, a.entry_sp, 0x1000,
	                               0x766d2020u, 0, 0, 0xa1adu}));
	assert(wrong_call_sp.stage == NS_VM_PAYLOAD_FAILED);
	NsVmPayloadOutcomeState wrong_result_sp;
	assert(wrong_result_sp.arm(a)); complete_epilogue(wrong_result_sp, a);
	assert(wrong_result_sp.dispatch({0x68067db8u, a.entry_sp, a.continuation,
	                                0, 0, a.continuation, 0}));
	assert(wrong_result_sp.dispatch({0x68067dbcu, a.entry_sp + 4,
	                                a.continuation, 0, 0, 0, 0}));
	assert(wrong_result_sp.dispatch({0x68067da0u, a.entry_sp + 4, 0x1000,
	                                0x766d2020u, 0, 0, 0xa1adu}));
	assert(!wrong_result_sp.dispatch({0x68067da0u, a.entry_sp, 0x1002,
	                                 0, 0x3f, 0, 0}));
	assert(wrong_result_sp.stage == NS_VM_PAYLOAD_FAILED);
	/* Outcome consumption is idempotent: a later visit cannot overwrite it. */
	assert(!full.dispatch({0x68067da0u, a.entry_sp + 4, 0x1002, 0xffce, 0, 0, 0}));
	assert(full.vm_err == 0 && full.vm_attrs == 0x3f);

	/* An unrelated instruction is ignored, while a conflicting exact seam fails
	 * closed and cannot be resurrected by later valid evidence. */
	NsVmPayloadOutcomeState bad;
	assert(bad.arm(a));
	for (unsigned i = 0; i < 1000u; ++i)
		assert(!bad.step(step(a.payload_mp, 0x1234, 0x1236, 0, 0, 0)));
	assert(bad.stage == NS_VM_PAYLOAD_INNER_MOVEM);
	assert(bad.rejects == 0);
	assert(!bad.step(step(a.payload_mp, 0x78f0, 0x78f2, 0x4cee, a.frame_a6, 0,
	                          0x1cf8, 0xdead, a.saved_a6)));
	assert(bad.stage == NS_VM_PAYLOAD_FAILED && bad.rejects == 1);
	assert(bad.reject_from_stage == NS_VM_PAYLOAD_INNER_MOVEM);
	assert(!bad.arm(a));
	NsVmPayloadOutcomeState reordered;
	assert(reordered.arm(a));
	assert(!reordered.step(step(a.payload_mp, 0x78f6, 0x78f8,
	                            0x4e5e, a.frame_a6, 0)));
	assert(reordered.stage == NS_VM_PAYLOAD_FAILED);
	assert(!reordered.step(step(a.payload_mp, 0x78f0, 0x78f2, 0x4cee,
	                            a.frame_a6, 0, 0x1cf8, 0xffca,
	                            a.saved_a6)));
	NsVmPayloadOutcomeState repeated;
	assert(repeated.arm(a));
	const NsVmPayloadStep accepted = step(a.payload_mp, 0x78f0, 0x78f2,
	        0x4cee, a.frame_a6, 0, 0x1cf8, 0xffca, a.saved_a6);
	assert(repeated.step(accepted));
	assert(repeated.stage == NS_VM_PAYLOAD_INNER_UNLK);
	assert(repeated.step(accepted));
	assert(repeated.stage == NS_VM_PAYLOAD_INNER_UNLK && repeated.rejects == 0);
	assert(repeated.step(accepted));
	assert(repeated.step(accepted));
	assert(repeated.stage == NS_VM_PAYLOAD_INNER_UNLK && repeated.rejects == 0);
	repeated.observe_raw(a.payload_mp + 0x1236u);
	assert(!repeated.step(accepted));
	assert(repeated.stage == NS_VM_PAYLOAD_FAILED);
	assert(repeated.reject_reason == NS_VM_PAYLOAD_REJECT_STEP_ORDER);
	NsVmPayloadOutcomeState altered_duplicate;
	assert(altered_duplicate.arm(a));
	assert(altered_duplicate.step(accepted));
	NsVmPayloadStep altered = accepted; altered.a6++;
	assert(!altered_duplicate.step(altered));
	assert(altered_duplicate.stage == NS_VM_PAYLOAD_FAILED);
	assert(altered_duplicate.reject_reason == NS_VM_PAYLOAD_REJECT_STEP_ORDER);
	NsVmPayloadOutcomeState future;
	assert(future.arm(a));
	assert(!future.step(step(a.payload_mp, 0x6db0, 0x6db2, 0x4cee,
	                         a.saved_a6, 0, 0x1cf8, 0xfe9e,
	                         a.continuation)));
	assert(future.stage == NS_VM_PAYLOAD_FAILED);
	assert(future.reject_from_stage == NS_VM_PAYLOAD_INNER_MOVEM);
	NsVmPayloadOutcomeState timed_out;
	assert(timed_out.arm(a));
	assert(!timed_out.expire());
	assert(timed_out.reject_reason == NS_VM_PAYLOAD_REJECT_HORIZON);
	assert(timed_out.reject_from_stage == NS_VM_PAYLOAD_INNER_MOVEM);

	/* Exercise every predicate field at every stage. Bit N corresponds to the
	 * NsVmPayloadRejectDetail value N, keeping the table visibly exhaustive. */
	const uint32_t field_masks[8] = {
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A6) | (1u << NS_VM_PAYLOAD_DETAIL_WORD2) |
		(1u << NS_VM_PAYLOAD_DETAIL_WORD4) | (1u << NS_VM_PAYLOAD_DETAIL_STACK_WORD),
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A6),
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A6) | (1u << NS_VM_PAYLOAD_DETAIL_A7) |
		(1u << NS_VM_PAYLOAD_DETAIL_STACK_WORD),
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A6) | (1u << NS_VM_PAYLOAD_DETAIL_A7),
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A6) | (1u << NS_VM_PAYLOAD_DETAIL_WORD2) |
		(1u << NS_VM_PAYLOAD_DETAIL_WORD4) | (1u << NS_VM_PAYLOAD_DETAIL_STACK_WORD),
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A6),
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A7) | (1u << NS_VM_PAYLOAD_DETAIL_WORD2) |
		(1u << NS_VM_PAYLOAD_DETAIL_STACK_WORD),
		(1u << NS_VM_PAYLOAD_DETAIL_RAW_R24) | (1u << NS_VM_PAYLOAD_DETAIL_OPCODE) |
		(1u << NS_VM_PAYLOAD_DETAIL_A7) | (1u << NS_VM_PAYLOAD_DETAIL_STACK_WORD)
	};
	for (unsigned si = 0; si < 8u; ++si) {
		const NsVmPayloadOutcomeStage target =
			(NsVmPayloadOutcomeStage)(NS_VM_PAYLOAD_INNER_MOVEM + si);
		for (uint32_t detail = NS_VM_PAYLOAD_DETAIL_RAW_R24;
		     detail <= NS_VM_PAYLOAD_DETAIL_STACK_WORD; ++detail) {
			if (!(field_masks[si] & (1u << detail))) continue;
			NsVmPayloadOutcomeState field_bad;
			advance_to(field_bad, a, target);
			NsVmPayloadStep e = valid_step(target, a);
			switch (detail) {
			case NS_VM_PAYLOAD_DETAIL_RAW_R24: e.raw_r24++; break;
			case NS_VM_PAYLOAD_DETAIL_OPCODE: e.opcode++; break;
			case NS_VM_PAYLOAD_DETAIL_A6: e.a6++; break;
			case NS_VM_PAYLOAD_DETAIL_A7: e.a7++; break;
			case NS_VM_PAYLOAD_DETAIL_WORD2: e.word2++; break;
			case NS_VM_PAYLOAD_DETAIL_WORD4: e.word4++; break;
			case NS_VM_PAYLOAD_DETAIL_STACK_WORD: e.stack_word++; break;
			default: assert(false);
			}
			assert(!field_bad.step(e));
			assert(field_bad.reject_reason == NS_VM_PAYLOAD_REJECT_STEP_MISMATCH);
			assert(field_bad.reject_detail == detail);
			assert(field_bad.reject_observed == field_bad.reject_expected + 1u);
		}
	}
	NsVmPayloadOutcomeState first_field;
	advance_to(first_field, a, NS_VM_PAYLOAD_INNER_RTS);
	NsVmPayloadStep multi = valid_step(NS_VM_PAYLOAD_INNER_RTS, a);
	multi.raw_r24++; multi.opcode++; multi.a6++;
	assert(!first_field.step(multi));
	assert(first_field.reject_detail == NS_VM_PAYLOAD_DETAIL_RAW_R24);

	NsVmPayloadOutcomeState forged;
	NsVmPayloadArmEvidence wrong = a; wrong.inner_link++;
	assert(!forged.arm(wrong));
	assert(forged.stage == NS_VM_PAYLOAD_FAILED);
	assert(forged.reject_reason == NS_VM_PAYLOAD_REJECT_ARM_INNER_LINK);
	assert(forged.reject_observed == wrong.inner_link);
	assert(forged.reject_expected == a.inner_link);
	NsVmPayloadOutcomeState claimed_wrong_owner;
	wrong = a; wrong.frame_a6 -= 0x3eu;
	assert(!claimed_wrong_owner.arm(wrong));
	assert(claimed_wrong_owner.reject_reason == NS_VM_PAYLOAD_REJECT_ARM_FRAME_A6);
	assert(claimed_wrong_owner.reject_observed == wrong.frame_a6);
	assert(claimed_wrong_owner.reject_expected == a.payload_a6);
	NsVmPayloadOutcomeState wrapped;
	wrong = a; wrong.payload_mp = 0xfffffff0u; wrong.pc = wrong.payload_mp + 0x7782u;
	assert(!wrapped.arm(wrong) && wrapped.stage == NS_VM_PAYLOAD_FAILED);

	puts("vm payload outcome state: PASS");
	return 0;
}
