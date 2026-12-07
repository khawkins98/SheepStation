#include "Unix/post_makeready_join_state.h"

#include <assert.h>
#include <stdio.h>

static NsPostMakeReadySnapshot snap(uint32_t tcb, uint32_t pc)
{
	NsPostMakeReadySnapshot s = {};
	s.tcb = tcb; s.context = 0x2000; s.state_word = 0x00020000;
	s.flags = 0x55; s.saved_pc = pc; s.saved_msr = 0x30;
	return s;
}

static NsPostMakeReadyJoin owned_resume(uint32_t entry)
{
	NsPostMakeReadyJoin j;
	assert(j.bind_provider(true, snap(0x1000, 0x5000)));
	assert(j.unready(0x1000, snap(0x1000, 0x5000), 0x00f23308));
	assert(j.unready_returned(0x00f23308, snap(0x1000, 0x5004)));
	assert(j.ready(0x9000, snap(0x1000, 0x5004), 0x00f25708));
	assert(j.ready_returned(0x00f25708, snap(0x1000, 0x5008)));
	assert(j.legacy_census_dispatched(0x00f24394, snap(0x1000, 0x5008)));
	assert(j.legacy_census_rfi(0x00f24524, 0x1000, snap(0x1000, 0x5008), entry, 0xd032));
	assert(j.legacy_census_resumed(entry, 0x1000));
	return j;
}

static NsPostMrFe01Lifecycle complete_fe01(uint32_t ret, uint32_t ret_word,
	                                       uint8_t mode)
{
	NsPostMrFe01Lifecycle f;
	assert(f.arm(7, 0x1000, 0x2000, 0x68069740, 0x50001000,
	             0xab780000, 0xfe01));
	assert(f.cursor(0x68069754, 0xaf780002));
	assert(f.cursor_retired(0x68069758, 0x9481fffc, 0x50001002, 0x4e71));
	assert(f.branch(0x6806e19c, 0x408a0729));
	assert(f.branch_successor(0x6806e8c4, 0x0fff0001));
	assert(f.legacy_census_dispatch(true, 0x00f24394, 0x8b3f0018,
	                  0x9000, 0x1000, 0x2000, ret, 0x30));
	assert(f.legacy_census_rfi(true, 0x1000, 0x2000, ret, 0x30));
	assert(f.returned(0x1000, ret, ret_word, mode));
	assert(f.source(0x1000, 0x68fff740, 0x50002000));
	assert(f.loaded(0x1000, 0x50002000));
	assert(f.fetched(0x1000, 0x4e71));
	assert(f.branched(0x1000));
	assert(f.restore_target(0x1000, 0x6806cdd8));
	assert(f.postfetch(0x1000, 0x50002000, 0x4e71));
	return f;
}

static void finish_window_fe01(NsPostMrFe01Lifecycle &f, bool stage_next)
{
	assert(f.cursor(0x68069754, 0xaf780002));
	assert(f.cursor_retired(0x68069758, 0x9481fffc, f.active.source_r24 + 2, 0x4e71));
	assert(f.branch(0x6806e19c, 0x408a0729));
	assert(f.branch_successor(0x6806e8c4, 0x0fff0001));
	if (stage_next) f.candidate(0x0fff0001);
	assert(f.legacy_census_dispatch(true, 0x00f24394, 0x8b3f0018,
	                  0x9000, 0x1000, 0x2000, 0x6806e1a0, 0x30));
	assert(f.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a0, 0x30));
	assert(f.returned(0x1000, 0x6806e1a0, 0x8023010c, 1));
	assert(f.source(0x1000, 0x7000, 0x8000));
	assert(f.loaded(0x1000, 0x8000));
	assert(f.fetched(0x1000, 0x4e71));
	assert(f.branched(0x1000));
	assert(f.restore_target(0x1000, 0x6806cdd8));
	assert(f.postfetch(0x1000, 0x8000, 0x4e71));
}

int main()
{
	const uint32_t blue = 0x1000, cb = 0x2000;
	auto sel_step = [&](NsPostMrFinalSelection &s, uint32_t pc, uint32_t word,
	                    uint32_t r30, uint32_t r31, uint32_t r25,
	                    uint32_t r6, uint32_t current, uint32_t published_srr0, uint32_t r10) {
		return s.observe(pc, word, true, NsPostMrFe01Lifecycle::ROUTE_CANONICAL,
		                 blue, cb, true, r30, cb, r31, r25,
		                 r6, true, true, current, cb, published_srr0,
		                 pc == 0x00f24524u ? 0x0000d032u : 0u, r10, 0x0000d032u);
	};
	NsPostMrFinalSelection same;
	same.arm(1);
	assert(sel_step(same, 0x00f24460, 0x7d9ef800, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f24464, 0x572806f7, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f24468, 0x408e00e0, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f2446c, 0x408200dc, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f24470, 0x4bfff2e1, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f244cc, 0x81010edc, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f244d0, 0x7c3042a6, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f244d4, 0x7d8803a6, blue, blue, 0, cb, blue, 0, 0));
	assert(sel_step(same, 0x00f244d8, 0x7d5a03a6, blue, blue, 0, cb, blue, 0, 0x6806e1a0));
	assert(sel_step(same, 0x00f244dc, 0x7d7b03a6, blue, blue, 0, cb, blue, 0x6806e1a0, 0));
	NsPostMrFinalSelection wrong_srr = same;
	assert(!sel_step(wrong_srr, 0x00f24524, 0x4c000064, blue, blue, 0, cb, blue, 0, 0));
	NsPostMrFinalSelection wrong_srr1 = same;
	assert(!wrong_srr1.observe(0x00f24524, 0x4c000064, true,
	                          NsPostMrFe01Lifecycle::ROUTE_CANONICAL,
	                          blue, cb, true, blue, cb, blue, 0, cb,
	                          true, true, blue, cb, 0x6806e1a0, 0, 0, 0xd032));
	assert(sel_step(same, 0x00f24524, 0x4c000064, blue, blue, 0, cb, blue, 0x6806e1a0, 0));
	assert(sel_step(same, 0x6806e1a0, 0x8023010c, blue, blue, 0, cb, blue, 0x6806e1a0, 0));
	assert(same.stage == NsPostMrFinalSelection::COMPLETE && !same.full_path);
	auto common_failure = [&](NsPostMrFinalSelection::Stage stage, uint32_t pc,
	                          uint32_t word, bool word_valid, uint32_t r6,
	                          bool current_valid, bool context_valid,
	                          uint32_t current, uint32_t current_cb,
	                          uint32_t expected_mask) {
		NsPostMrFinalSelection s;
		s.arm(99); s.stage = stage; s.selected_tcb = blue; s.selected_cb = cb;
		assert(!s.observe(pc, word, word_valid, NsPostMrFe01Lifecycle::ROUTE_CANONICAL,
		                  blue, cb, true, blue, cb, blue, 0, r6,
		                  current_valid, context_valid,
		                  current, current_cb, 0, 0, 0, 0));
		assert(s.stage == NsPostMrFinalSelection::FAILED);
		assert(s.common_failure.mask == expected_mask);
		assert(s.common_failure.stage == stage && s.common_failure.pc == pc &&
		       s.common_failure.word == word && s.common_failure.word_valid == word_valid &&
		       s.common_failure.r6 == r6 &&
		       s.common_failure.kdp_current_valid == current_valid &&
		       s.common_failure.kdp_context_valid == context_valid &&
		       s.common_failure.kdp_current == current && s.common_failure.kdp_cb == current_cb &&
		       s.common_failure.expected_tcb == blue && s.common_failure.expected_cb == cb);
	};
	const NsPostMrFinalSelection::Stage common_stages[] = {
		NsPostMrFinalSelection::SAME_SUCCESSOR, NsPostMrFinalSelection::COMMON0
	};
	for (NsPostMrFinalSelection::Stage stage : common_stages) {
		common_failure(stage, 0x00f244cc, 0x81010edc, false, cb, true, true,
		               blue, cb, NsPostMrFinalSelection::COMMON_FAIL_WORD_READ);
		common_failure(stage, 0x00f244d0, 0x81010edc, true, cb, true, true,
		               blue, cb, NsPostMrFinalSelection::COMMON_FAIL_PC);
		common_failure(stage, 0x00f244cc, 0, true, cb, true, true,
		               blue, cb, NsPostMrFinalSelection::COMMON_FAIL_WORD);
		common_failure(stage, 0x00f244cc, 0x81010edc, true, cb, false, true,
		               0, cb, NsPostMrFinalSelection::COMMON_FAIL_KDP_CURRENT_READ);
		common_failure(stage, 0x00f244cc, 0x81010edc, true, cb, true, false,
		               blue, 0, NsPostMrFinalSelection::COMMON_FAIL_KDP_CONTEXT_READ);
		common_failure(stage, 0x00f244cc, 0x81010edc, true, cb, true, true,
		               0x3000, cb, NsPostMrFinalSelection::COMMON_FAIL_CURRENT);
		common_failure(stage, 0x00f244cc, 0x81010edc, true, cb, true, true,
		               blue, 0x3000, NsPostMrFinalSelection::COMMON_FAIL_CONTEXT);
	}
	/* r6 is proved on the FULL path only. f2462c loads it with lwz r6,0x88(r30),
	 * so a mismatch there is a real retirement failure. */
	common_failure(NsPostMrFinalSelection::COMMON0, 0x00f244cc, 0x81010edc, true,
	               0x3000, true, true, blue, cb, NsPostMrFinalSelection::COMMON_FAIL_R6);
	/* ...and must NOT be imposed on the same-task path, where nothing between
	 * f24460 and f244cc writes r6, so it still carries the prologue's
	 * [KDP-0x14] current context -- the Alternate ContextBlock 0x68fff400
	 * during a native excursion. Measured live 2026-09-02 as the sole failing
	 * bit (mask=0x80) while every KDP identity check passed. Accepting an
	 * arbitrary r6 here must not relax anything else: the KDP task/context
	 * checks above still reject, and the full raw-SRR/rfi/successor chain below
	 * must still complete. */
	{
		const uint32_t alt_cb = 0x68fff400;
		NsPostMrFinalSelection same_alt_r6;
		same_alt_r6.arm(7);
		assert(sel_step(same_alt_r6, 0x00f24460, 0x7d9ef800, blue, blue, 0, alt_cb, blue, 0, 0));
		assert(sel_step(same_alt_r6, 0x00f24464, 0x572806f7, blue, blue, 0, alt_cb, blue, 0, 0));
		assert(sel_step(same_alt_r6, 0x00f24468, 0x408e00e0, blue, blue, 0, alt_cb, blue, 0, 0));
		assert(sel_step(same_alt_r6, 0x00f2446c, 0x408200dc, blue, blue, 0, alt_cb, blue, 0, 0));
		assert(sel_step(same_alt_r6, 0x00f24470, 0x4bfff2e1, blue, blue, 0, alt_cb, blue, 0, 0));
		/* the join that previously censored the whole receipt */
		assert(sel_step(same_alt_r6, 0x00f244cc, 0x81010edc, blue, blue, 0, alt_cb, blue, 0, 0));
		assert(same_alt_r6.common_failure.mask == 0);
		assert(sel_step(same_alt_r6, 0x00f244d0, 0x7c3042a6, blue, blue, 0, alt_cb, blue, 0, 0));
		assert(sel_step(same_alt_r6, 0x00f244d4, 0x7d8803a6, blue, blue, 0, alt_cb, blue, 0, 0));
		assert(sel_step(same_alt_r6, 0x00f244d8, 0x7d5a03a6, blue, blue, 0, alt_cb, blue, 0, 0x6806e1a0));
		assert(sel_step(same_alt_r6, 0x00f244dc, 0x7d7b03a6, blue, blue, 0, alt_cb, blue, 0x6806e1a0, 0));
		assert(sel_step(same_alt_r6, 0x00f24524, 0x4c000064, blue, blue, 0, alt_cb, blue, 0x6806e1a0, 0));
		assert(sel_step(same_alt_r6, 0x6806e1a0, 0x8023010c, blue, blue, 0, alt_cb, blue, 0x6806e1a0, 0));
		assert(same_alt_r6.stage == NsPostMrFinalSelection::COMPLETE && !same_alt_r6.full_path);
		assert(!same_alt_r6.censored);
		/* the same-path KDP identity checks are retained, not relaxed */
		common_failure(NsPostMrFinalSelection::SAME_SUCCESSOR, 0x00f244cc, 0x81010edc,
		               true, alt_cb, true, true, 0x3000, cb,
		               NsPostMrFinalSelection::COMMON_FAIL_CURRENT);
		common_failure(NsPostMrFinalSelection::SAME_SUCCESSOR, 0x00f244cc, 0x81010edc,
		               true, alt_cb, true, true, blue, 0x3000,
		               NsPostMrFinalSelection::COMMON_FAIL_CONTEXT);
	}
	/* The sealed static ROM patch uses mtctr/bctr, but the running relocated
	 * MacOS.elf retains mtsrr0/mtsrr1/rfi. Never admit static-realm words here. */
	NsPostMrFinalSelection patched_mtctr = same;
	patched_mtctr.stage = NsPostMrFinalSelection::COMMON3;
	assert(!sel_step(patched_mtctr, 0x00f244d8, 0x7d4903a6,
	                 blue, blue, 0, cb, blue, 0, 0x6806e1a0));
	NsPostMrFinalSelection patched_bctr = same;
	patched_bctr.stage = NsPostMrFinalSelection::RAW_RFI;
	patched_bctr.target = 0x6806e1a0; patched_bctr.restorable_msr = 0xd032;
	assert(!sel_step(patched_bctr, 0x00f24524, 0x4e800420,
	                 blue, blue, 0, cb, blue, 0x6806e1a0, 0));
	auto drive_same = [&](NsPostMrFinalSelection &s, uint32_t selected,
	                     uint32_t target, uint32_t target_word) {
		assert(sel_step(s, 0x00f24460, 0x7d9ef800, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f24464, 0x572806f7, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f24468, 0x408e00e0, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f2446c, 0x408200dc, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f24470, 0x4bfff2e1, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f244cc, 0x81010edc, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f244d0, 0x7c3042a6, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f244d4, 0x7d8803a6, selected, selected, 0, cb, selected, 0, 0));
		assert(sel_step(s, 0x00f244d8, 0x7d5a03a6, selected, selected, 0, cb, selected, 0, target));
		assert(sel_step(s, 0x00f244dc, 0x7d7b03a6, selected, selected, 0, cb, selected, target, 0));
		assert(sel_step(s, 0x00f24524, 0x4c000064, selected, selected, 0, cb, selected, target, 0));
		assert(sel_step(s, target, target_word, selected, selected, 0, cb, selected, target, 0));
	};
	NsPostMrFinalSelection retries; retries.arm(3);
	assert(sel_step(retries, 0x00f24460, 0x7d9ef800, 0x3000, 0x3000, 0,
	                cb, 0x3000, 0, 0));
	assert(retries.stage == NsPostMrFinalSelection::FINAL && retries.inert_attempts == 1);
	drive_same(retries, blue, 0x68060000, 0x60000000);
	assert(retries.stage == NsPostMrFinalSelection::FINAL && retries.inert_attempts == 2);
	drive_same(retries, blue, 0x6806e1a4, 0x807f0710);
	assert(retries.stage == NsPostMrFinalSelection::COMPLETE && retries.attempts == 3 &&
	       retries.provider_attempts == 2 && retries.landmarks == 24 && !retries.overflow);
	NsPostMrFinalSelection selection_capped = retries;
	selection_capped.stage = NsPostMrFinalSelection::FINAL;
	selection_capped.attempts = NsPostMrFinalSelection::DECISION_CAP;
	assert(!sel_step(selection_capped, 0x00f24460, 0x7d9ef800, blue, blue, 0, cb, blue, 0, 0));
	assert(selection_capped.overflow && selection_capped.attempts == 33 &&
	       selection_capped.landmarks == 24);
	NsPostMrFinalSelection provider_capped; provider_capped.arm(4);
	provider_capped.provider_attempts = NsPostMrFinalSelection::PROVIDER_ATTEMPT_CAP;
	assert(!sel_step(provider_capped, 0x00f24460, 0x7d9ef800,
	                 blue, blue, 0, cb, blue, 0, 0));
	assert(provider_capped.overflow && provider_capped.landmarks == 0);
	NsPostMrFinalSelection landmark_capped; landmark_capped.arm(5);
	landmark_capped.stage = NsPostMrFinalSelection::CMP;
	landmark_capped.landmarks = NsPostMrFinalSelection::LANDMARK_CAP;
	assert(!sel_step(landmark_capped, 0x00f24464, 0x572806f7,
	                 blue, blue, 0, cb, blue, 0, 0));
	assert(landmark_capped.overflow && landmark_capped.landmarks == 65);
	NsPostMrFe01Lifecycle consumed;
	consumed.active.generation = 9; consumed.active.rac_token = 90; consumed.active.tcb = blue;
	consumed.active.context = cb; consumed.stage = NsPostMrFe01Lifecycle::NATIVE_DISPATCH;
	assert(consumed.selection_returned(9, 90, blue, cb, 0x6806e1a4, 0x807f0710, 2));
	assert(consumed.stage == NsPostMrFe01Lifecycle::RESTORE_SOURCE);
	assert(!consumed.selection_returned(9, 90, blue, cb, 0x6806e1a4, 0x807f0710, 2));
	assert(consumed.stage == NsPostMrFe01Lifecycle::FAILED);
	NsPostMrFe01Lifecycle end_to_end;
	end_to_end.active.generation = 10; end_to_end.active.rac_token = 100; end_to_end.active.tcb = blue;
	end_to_end.active.context = cb; end_to_end.active_selected = 1;
	end_to_end.stage = NsPostMrFe01Lifecycle::NATIVE_DISPATCH;
	assert(end_to_end.selection_returned(10, 100, blue, cb, 0x6806e1a4, 0x807f0710, 2));
	assert(end_to_end.source(blue, 0x4000, 0x5000));
	assert(end_to_end.loaded(blue, 0x5000)); assert(end_to_end.fetched(blue, 0x4e71));
	assert(end_to_end.branched(blue)); assert(end_to_end.restore_target(blue, 0x6806cdd8));
	assert(end_to_end.postfetch(blue, 0x5000, 0x4e71));
	assert(end_to_end.stage == NsPostMrFe01Lifecycle::COMPLETE && end_to_end.completed == 1);
	NsPostMakeReadyJoin shared;
	shared.provider = snap(blue, cb); shared.generation = 10;
	shared.resume_pc = 0x6806e1a4; shared.stage = NS_POST_MR_AWAIT_CONSUMER;
	assert(shared.restore_arm(blue, 0x6806e1a4, 0x807f0710));
	assert(shared.restore_bind(blue, 0x4000, 0x5000));
	assert(shared.restore_loaded(blue, 0x5000)); assert(shared.restore_fetched(blue, 0x4e71));
	assert(shared.restore_branched(blue)); assert(shared.restore_target(blue));
	assert(shared.boundary(true, blue, 0x68069740, 0x5000, 0x6000, 0x4e71));
	assert(shared.next68k.valid && end_to_end.stage == NsPostMrFe01Lifecycle::COMPLETE);
	assert(!shared.general_receipt_open());
	const uint64_t general_consumers = shared.consumers;
	const uint8_t general_restore_stage = shared.restore_stage;
	const uint32_t general_resume = shared.resume_pc;
	NsPostMrFe01Lifecycle second_cycle;
	second_cycle.active.generation = 10; second_cycle.active.rac_token = 101;
	second_cycle.active.tcb = blue; second_cycle.active.context = cb;
	second_cycle.active_selected = 1; second_cycle.stage = NsPostMrFe01Lifecycle::NATIVE_DISPATCH;
	assert(second_cycle.selection_returned(10, 101, blue, cb,
	                                       0x6806e1a4, 0x807f0710, 2));
	assert(second_cycle.source(blue, 0x4100, 0x5100));
	/* This is the production integration guard: the second FE rail advances,
	 * while the already-valid general receipt receives no restore landmark. */
	if (shared.general_receipt_open()) assert(shared.restore_bind(blue, 0x4100, 0x5100));
	assert(second_cycle.loaded(blue, 0x5100)); assert(second_cycle.fetched(blue, 0x4e71));
	assert(second_cycle.branched(blue)); assert(second_cycle.restore_target(blue, 0x6806cdd8));
	assert(second_cycle.postfetch(blue, 0x5100, 0x4e71));
	assert(second_cycle.stage == NsPostMrFe01Lifecycle::COMPLETE &&
	       shared.consumers == general_consumers && shared.restore_stage == general_restore_stage &&
	       shared.resume_pc == general_resume && !shared.restore_mismatch);
	NsPostMrFe01Lifecycle cross_join;
	cross_join.active.generation = 10; cross_join.active.rac_token = 101;
	cross_join.active.tcb = blue; cross_join.active.context = cb;
	cross_join.stage = NsPostMrFe01Lifecycle::NATIVE_DISPATCH;
	assert(!cross_join.selection_returned(10, 100, blue, cb,
	                                      0x6806e1a4, 0x807f0710, 2));
	assert(cross_join.stage == NsPostMrFe01Lifecycle::FAILED);
	NsPostMrFinalSelection wrong_successor;
	wrong_successor.arm(1);
	assert(sel_step(wrong_successor, 0x00f24460, 0x7d9ef800, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(wrong_successor, 0x00f24464, 0x572806f7, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(wrong_successor, 0x00f24468, 0x408e00e0, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(!sel_step(wrong_successor, 0x00f2446c, 0x408200dc, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(wrong_successor.stage == NsPostMrFinalSelection::FAILED);
	assert(!sel_step(wrong_successor, 0x00f24548, 0x821f0064,
	                 blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(wrong_successor.stage == NsPostMrFinalSelection::FAILED);
	NsPostMrFinalSelection fullsel;
	fullsel.arm(2);
	assert(sel_step(fullsel, 0x00f24460, 0x7d9ef800, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(fullsel, 0x00f24464, 0x572806f7, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(fullsel, 0x00f24468, 0x408e00e0, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(fullsel, 0x00f24548, 0x821f0064, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(fullsel, 0x00f2462c, 0x80de0088, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(fullsel, 0x00f24630, 0x8393fcc0, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(fullsel, 0x00f2463c, 0x93d3fff8, blue, 0x3000, 0, cb, 0x3000, 0, 0));
	assert(sel_step(fullsel, 0x00f24640, 0x90d3ffec, blue, 0x3000, 0, cb, blue, 0, 0));
	assert(sel_step(fullsel, 0x00f248e8, 0x4bfffbe4, blue, 0x3000, 0, cb, blue, 0, 0));
	assert(sel_step(fullsel, 0x00f244cc, 0x81010edc, blue, 0x3000, 0, cb, blue, 0, 0));
	assert(fullsel.full_path && fullsel.stage == NsPostMrFinalSelection::COMMON1);
	NsPostMrFinalSelection wrong_same = same;
	wrong_same.stage = NsPostMrFinalSelection::SAME_BRANCH;
	assert(!sel_step(wrong_same, 0x00f24470, 0, blue, blue, 0, cb, blue, 0, 0));
	NsPostMrFinalSelection wrong_retire = fullsel;
	wrong_retire.stage = NsPostMrFinalSelection::FULL_RETIRE;
	assert(!sel_step(wrong_retire, 0x00f24630, 0, blue, blue, 0, cb, blue, 0, 0));
	NsPostMrFinalSelection wrong_storeback = fullsel;
	wrong_storeback.stage = NsPostMrFinalSelection::FULL_READBACK;
	assert(!sel_step(wrong_storeback, 0x00f24640, 0, blue, blue, 0, cb, blue, 0, 0));
	NsPostMrFe01WindowConfig wc = {};
	assert(ns_post_mr_fe01_window_parse("0:1", &wc) && wc.skip == 0 && wc.take == 1);
	assert(ns_post_mr_fe01_window_parse("1000000000:4", &wc));
	const char *bad_window[] = { "", "1", "1:", ":1", "-1:1", "1:0", "1:5",
	                             "1000000001:1", "1:1x", " 1:1", "1: 1" };
	for (unsigned i = 0; i < sizeof(bad_window) / sizeof(bad_window[0]); ++i)
		assert(!ns_post_mr_fe01_window_parse(bad_window[i], &wc));
	assert(!strcmp(ns_post_mr_restore_mode_label(0), "none"));
	assert(!strcmp(ns_post_mr_restore_mode_label(1), "full-context"));
	assert(!strcmp(ns_post_mr_restore_mode_label(2), "post-r1"));
	assert(!strcmp(ns_post_mr_restore_mode_label(3), "post-r3"));
	assert(!strcmp(ns_post_mr_restore_mode_label(99), "none"));
	NsPostMrFe01Lifecycle fe_full = complete_fe01(
		0x6806e1a0, 0x8023010c, NsPostMakeReadyJoin::NS_POST_MR_RESTORE_FULL_CONTEXT);
	NsPostMrFe01Lifecycle fe_r1 = complete_fe01(
		0x6806e1a4, 0x807f0710, NsPostMakeReadyJoin::NS_POST_MR_RESTORE_POST_R1);
	NsPostMrFe01Lifecycle fe_r3 = complete_fe01(
		0x6806e1a8, 0x88c30000, NsPostMakeReadyJoin::NS_POST_MR_RESTORE_POST_R3);
	assert(fe_full.completed == 1 && fe_r1.completed == 1 && fe_r3.completed == 1);
	assert(fe_r1.first.complete && fe_r1.last.return_mode ==
	       NsPostMakeReadyJoin::NS_POST_MR_RESTORE_POST_R1);
	NsPostMrFe01Lifecycle pending;
	assert(pending.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                   0xab780000, 0xfe01));
	assert(pending.pending() && !pending.branch(0x6806e19c, 0x408a0729));
	assert(pending.replay == 1 && pending.started == 1 && pending.completed == 0);
	assert(!pending.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                    0xab780000, 0xfe01));
	assert(pending.replay == 2);
	assert(!pending.owner(true, 0x2000, 0x1000, 0x2000));
	assert(pending.owner_loss == 1 && pending.stage == NsPostMrFe01Lifecycle::FAILED);
	NsPostMrFe01Lifecycle wrong_cb;
	assert(wrong_cb.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                    0xab780000, 0xfe01));
	assert(!wrong_cb.owner(true, 0x1000, 0x1000, 0x3000));
	assert(wrong_cb.owner_loss == 1 && wrong_cb.stage == NsPostMrFe01Lifecycle::FAILED);
	NsPostMrFe01Lifecycle delayed_taken;
	assert(delayed_taken.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                         0xab780000, 0xfe01));
	assert(delayed_taken.cursor(0x68069754, 0xaf780002));
	assert(delayed_taken.cursor_retired(0x68069758, 0x9481fffc, 0x5002, 0x4e71));
	assert(delayed_taken.branch(0x6806e19c, 0x408a0729));
	assert(!delayed_taken.branch_successor(0x6806e8c0, 0x60000000));
	assert(delayed_taken.stage == NsPostMrFe01Lifecycle::FAILED);
	NsPostMrFe01Lifecycle direct_fe;
	assert(direct_fe.arm(3, 0x1000, 0x2000, 0x68069740, 0x5000,
	                  0xab780000, 0xfe01));
	assert(direct_fe.cursor(0x68069754, 0xaf780002));
	assert(direct_fe.cursor_retired(0x68069758, 0x9481fffc, 0x5002, 0x4e71));
	assert(direct_fe.branch(0x6806e19c, 0x408a0729));
	assert(direct_fe.branch_successor(0x6806e1a0, 0x8023010c));
	assert(direct_fe.stage == NsPostMrFe01Lifecycle::RESTORE_SOURCE &&
	       direct_fe.active.return_mode == 1 && direct_fe.active.rac_token == 0);
	NsPostMrFe01Lifecycle stale;
	assert(stale.arm(4, 0x1000, 0x2000, 0x68069740, 0x5000,
	                 0xab780000, 0xfe01));
	assert(stale.cursor(0x68069754, 0xaf780002));
	assert(stale.cursor_retired(0x68069758, 0x9481fffc, 0x5002, 0));
	assert(stale.branch(0x6806e19c, 0x408a0729));
	assert(stale.branch_successor(0x6806e8c4, 0x0fff0001));
	assert(!stale.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a4, 0x30));
	assert(!stale.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a4, 0x30));
	assert(stale.stage == NsPostMrFe01Lifecycle::NATIVE_DISPATCH && stale.foreign_rfi == 2);
	assert(!stale.legacy_census_dispatch(true, 0x00f24394, 0x8b3f0018,
	                       0x1000, 0x2000, 0x3000, 0x6806e1a4, 0x30));
	assert(stale.stage == NsPostMrFe01Lifecycle::NATIVE_DISPATCH &&
	       stale.foreign_dispatch == 1);
	/* The scheduler's outgoing current task is deliberately absent here: live
	 * r30 selected Blue and only that selected snapshot owns the dispatch. */
	assert(stale.legacy_census_dispatch(true, 0x00f24394, 0x8b3f0018,
	                      0x9000, 0x1000, 0x2000, 0x6806e1a4, 0x30));
	assert(stale.active.dispatch_outgoing_tcb == 0x9000 &&
	       stale.active.dispatch_selected_tcb == 0x1000);
	assert(stale.stage == NsPostMrFe01Lifecycle::NATIVE_RFI);
	assert(!stale.legacy_census_rfi(true, 0x2000, 0x3000, 0x6806e1a4, 0x30));
	assert(stale.selected_rfi_identity_mismatch == 1);
	assert(!stale.legacy_census_dispatch(true, 0x00f24394, 0x8b3f0018,
	                       0x9000, 0x1000, 0x2000, 0x6806e1a4, 0x30));
	assert(stale.stale_dispatch == 1);
	const uint64_t matching_token = stale.active.dispatch_token;
	stale.active.dispatch_token++;
	assert(!stale.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a4, 0x30));
	assert(stale.stage == NsPostMrFe01Lifecycle::NATIVE_RFI && stale.stale_generation == 1);
	stale.active.dispatch_token = matching_token;
	assert(stale.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a4, 0x30));
	assert(stale.stage == NsPostMrFe01Lifecycle::RETURN_ENTRY);
	/* Non-window lifecycles never allocate row-local scheduler evidence. */
	assert(stale.scheduler_event_count == 0);
	NsPostMrFe01Lifecycle wrong_cursor;
	assert(wrong_cursor.arm(2, 0x1000, 0x2000, 0x68069740, 0x5000,
	                        0xab780000, 0xfe01));
	assert(wrong_cursor.cursor(0x68069754, 0xaf780002));
	assert(!wrong_cursor.cursor_retired(0x68069758, 0x9481fffc,
	                                    0x5004, 0x4e71));
	assert(wrong_cursor.stage == NsPostMrFe01Lifecycle::FAILED);
	NsPostMrFe01Lifecycle wrong_target = complete_fe01(
		0x6806e1a4, 0x807f0710, NsPostMakeReadyJoin::NS_POST_MR_RESTORE_POST_R1);
	wrong_target.stage = NsPostMrFe01Lifecycle::RESTORE_TARGET;
	assert(!wrong_target.restore_target(0x1000, 0x6806cdd4));
	assert(wrong_target.stage == NsPostMrFe01Lifecycle::FAILED);
	NsPostMrFe01Lifecycle wrong_order;
	assert(!wrong_order.cursor(0x68069754, 0xaf780002) && wrong_order.replay == 1);
	assert(!wrong_order.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                        0xab780000, 0x4e71));
	assert(wrong_order.mismatch == 1 && wrong_order.stage == NsPostMrFe01Lifecycle::IDLE);
	NsPostMrFe01Lifecycle overflow;
	overflow.started = NsPostMrFe01Lifecycle::CAP;
	assert(!overflow.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                     0xab780000, 0xfe01));
	assert(overflow.overflow == 1 && overflow.stage == NsPostMrFe01Lifecycle::SATURATED &&
	       overflow.suppress_hot_tail());
	for (unsigned i = 0; i < 100; ++i)
		assert(!overflow.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
		                     0xab780000, 0xfe01));
	assert(overflow.overflow == 1 && overflow.started == NsPostMrFe01Lifecycle::CAP &&
	       overflow.replay == 0 && overflow.mismatch == 0);
	NsPostMrFe01Lifecycle window;
	window.configure_window(3, 2);
	assert(!window.should_observe_arm());
	window.candidate(0x0fff0002);
	assert(window.candidate_count == 0);
	for (unsigned ordinal = 1; ordinal <= 3; ++ordinal) {
		window.candidate(0x0fff0001);
		assert(window.authenticated_starts == 0 && window.started == 0);
	}
	assert(window.candidate_count == 3 && window.capture_next &&
	       window.should_observe_arm());
	for (unsigned ordinal = 4; ordinal <= 5; ++ordinal) {
		const bool selected = window.arm(9, 0x1000, 0x2000, 0x68069740,
		                                 0x5000 + ordinal * 2, 0xab780000, 0xfe01);
		assert(selected);
		assert(window.cursor(0x68069754, 0xaf780002));
		assert(window.cursor_retired(0x68069758, 0x9481fffc,
		                             0x5002 + ordinal * 2, 0x4e71));
		assert(window.branch(0x6806e19c, 0x408a0729));
		assert(window.branch_successor(0x6806e8c4, 0x0fff0001));
		window.candidate(0x0fff0001); // natural KCall#1 stages the next selected cycle
		assert(window.legacy_census_dispatch(true, 0x00f24394, 0x8b3f0018,
		                       0x9000, 0x1000, 0x2000, 0x6806e1a0, 0x30));
		assert(window.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a0, 0x30));
		assert(window.returned(0x1000, 0x6806e1a0, 0x8023010c, 1));
		assert(window.source(0x1000, 0x7000, 0x8000 + ordinal * 2));
		assert(window.loaded(0x1000, 0x8000 + ordinal * 2));
		assert(window.fetched(0x1000, 0x4e71));
		assert(window.branched(0x1000));
		assert(window.restore_target(0x1000, 0x6806cdd8));
		assert(window.postfetch(0x1000, 0x8000 + ordinal * 2, 0x4e71));
	}
	assert(window.authenticated_starts == 2 && window.candidate_count == 5 &&
	       window.window_selected_started == 2 &&
	       window.window_selected_completed == 2 && window.started == 2 && window.completed == 2 &&
	       window.window_frozen && window.tail_suppressed &&
	       !strcmp(window.window_status(), "COMPLETE") && window.suppress_hot_tail());
	const uint64_t frozen_starts = window.authenticated_starts;
	assert(!window.arm(9, 0x1000, 0x2000, 0x68069740, 0x6000,
	                   0xab780000, 0xfe01));
	assert(window.authenticated_starts == frozen_starts);
	NsPostMrFe01Lifecycle not_reached;
	not_reached.configure_window(10, 1);
	assert(!strcmp(not_reached.window_status(), "NOT-REACHED"));
	assert(!not_reached.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                        0xab780000, 0xfe01));
	for (unsigned i = 0; i < 10; ++i) not_reached.candidate(0x0fff0001);
	assert(not_reached.capture_next && !strcmp(not_reached.window_status(), "NOT-REACHED"));
	NsPostMrFe01Lifecycle refused;
	refused.refuse_window();
	assert(!refused.should_observe_arm() &&
	       !strcmp(refused.window_status(), "CONFIG-ERROR"));
	NsPostMrFe01Lifecycle selected_pending;
	selected_pending.configure_window(0, 1);
	assert(selected_pending.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                           0xab780000, 0xfe01));
	assert(!strcmp(selected_pending.window_status(), "PENDING"));
	assert(!selected_pending.cursor(0x68069754, 0x60000000));
	assert(!strcmp(selected_pending.window_status(), "CENSORED"));
	NsPostMrFe01Lifecycle sched;
	sched.configure_window(0, 1);
	assert(sched.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                 0xab780000, 0xfe01));
	assert(sched.cursor(0x68069754, 0xaf780002));
	assert(sched.cursor_retired(0x68069758, 0x9481fffc, 0x5002, 0));
	assert(sched.branch(0x6806e19c, 0x408a0729));
	assert(sched.branch_successor(0x6806e8c4, 0x0fff0001));
	assert(!sched.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a0, 0x30));
	assert(!sched.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a0, 0x30));
	assert(sched.legacy_census_dispatch(true, 0x00f24394, 0x8b3f0018,
	                      0x9000, 0x1000, 0x2000, 0x6806e1a0, 0x30));
	assert(!sched.legacy_census_rfi(true, 0x2000, 0x3000, 0x6806e1a0, 0x30));
	assert(sched.legacy_census_rfi(true, 0x1000, 0x2000, 0x6806e1a0, 0x30));
	assert(sched.scheduler_event_count == 5 && sched.pretoken_rfi == 2 &&
	       sched.selected_rfi_identity_mismatch == 1 && sched.window_censored);
	NsPostMrFe01Lifecycle retry;
	retry.configure_window(0, 1); retry.active_selected = 1;
	retry.scheduler_read_retry(NsPostMrFe01Lifecycle::ROUTE_CANONICAL,
	                           0x00f24394, 0x9000, 0x1000);
	assert(retry.observer_read_retry == 1 &&
	       retry.observer_read_retry_site == 0x00f24394 && retry.window_censored &&
	       retry.scheduler_events[0].route == NsPostMrFe01Lifecycle::ROUTE_CANONICAL);
	NsPostMrFe01Lifecycle nonselected_retry;
	nonselected_retry.scheduler_read_retry(NsPostMrFe01Lifecycle::ROUTE_RAW,
	                                       0x00f24394, 0, 0);
	assert(nonselected_retry.foreign_dispatch == 1 &&
	       nonselected_retry.observer_read_retry == 0 &&
	       nonselected_retry.scheduler_event_count == 0);
	NsPostMrFe01Lifecycle nonselected_after_dispatch;
	nonselected_after_dispatch.stage = NsPostMrFe01Lifecycle::NATIVE_RFI;
	nonselected_after_dispatch.scheduler_read_retry(NsPostMrFe01Lifecycle::ROUTE_RAW,
	                                                0x00f24394, 0, 0);
	assert(nonselected_after_dispatch.stale_dispatch == 1 &&
	       nonselected_after_dispatch.foreign_dispatch == 0 &&
	       nonselected_after_dispatch.postdispatch_extra_dispatch == 0 &&
	       nonselected_after_dispatch.scheduler_event_count == 0);
	NsPostMrFe01Lifecycle selected_after_dispatch;
	selected_after_dispatch.configure_window(0, 1);
	selected_after_dispatch.active_selected = 1;
	selected_after_dispatch.stage = NsPostMrFe01Lifecycle::NATIVE_RFI;
	selected_after_dispatch.scheduler_read_retry(NsPostMrFe01Lifecycle::ROUTE_CANONICAL,
	                                             0x00f24394, 0x1000, 0x2000);
	assert(selected_after_dispatch.stale_dispatch == 1 &&
	       selected_after_dispatch.foreign_dispatch == 0 &&
	       selected_after_dispatch.postdispatch_extra_dispatch == 1 &&
	       selected_after_dispatch.observer_read_retry == 1 &&
	       selected_after_dispatch.scheduler_event_count == 1 &&
	       selected_after_dispatch.scheduler_events[0].stage_before ==
	           NsPostMrFe01Lifecycle::NATIVE_RFI &&
	       selected_after_dispatch.window_censored);
	retry.integration_failure(NsPostMrFe01Lifecycle::ROUTE_DECODE,
	                          0x6806e200, NsPostMrFe01Lifecycle::OBS_RESTORE_FETCH);
	assert(retry.scheduler_events[1].type == NsPostMrFe01Lifecycle::SCHED_OBSERVER_FAILURE &&
	       retry.scheduler_events[1].route == NsPostMrFe01Lifecycle::ROUTE_DECODE &&
	       retry.scheduler_events[1].outcome == NsPostMrFe01Lifecycle::OBS_RESTORE_FETCH);
	NsPostMrFe01Lifecycle full_ledger;
	full_ledger.configure_window(0, 1); full_ledger.active_selected = 1;
	for (unsigned i = 0; i < NsPostMrFe01Lifecycle::SCHED_CAP; ++i)
		full_ledger.scheduler_read_retry((i & 1) ? NsPostMrFe01Lifecycle::ROUTE_RAW :
		                                 NsPostMrFe01Lifecycle::ROUTE_DECODE,
		                                 0x00f24394, 0, 0);
	NsPostMrSchedulerEvent retained[NsPostMrFe01Lifecycle::SCHED_CAP];
	memcpy(retained, full_ledger.scheduler_events, sizeof(retained));
	full_ledger.scheduler_read_retry(NsPostMrFe01Lifecycle::ROUTE_CANONICAL,
	                                 0x00f24394, 0, 0);
	assert(full_ledger.scheduler_event_count == NsPostMrFe01Lifecycle::SCHED_CAP &&
	       full_ledger.scheduler_event_overflow && full_ledger.window_censored &&
	       !memcmp(retained, full_ledger.scheduler_events, sizeof(retained)));
	NsPostMrFe01Lifecycle partial;
	partial.configure_window(0, 2);
	assert(partial.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                   0xab780000, 0xfe01));
	finish_window_fe01(partial, true);
	assert(!partial.active_selected && partial.capture_next &&
	       !strcmp(partial.window_status(), "PARTIAL"));
	NsPostMrFe01Lifecycle noisy;
	noisy.configure_window(0, 1);
	assert(noisy.arm(1, 0x1000, 0x2000, 0x68069740, 0x5000,
	                 0xab780000, 0xfe01));
	++noisy.foreign_dispatch;
	finish_window_fe01(noisy, false);
	assert(noisy.window_censored && !strcmp(noisy.window_status(), "CENSORED"));
	assert(noisy.window[0].candidate_proxy_count == 0);
	NsPostMakeReadyJoin mode_full = owned_resume(0x6806e1a0);
	assert(mode_full.restore_arm(0x1000, 0x6806e1a0, 0x8023010c));
	NsPostMakeReadyJoin mode_r1 = owned_resume(0x6806e1a4);
	assert(mode_r1.restore_arm(0x1000, 0x6806e1a4, 0x807f0710));
	NsPostMakeReadyJoin mode_r3 = owned_resume(0x6806e1a8);
	assert(mode_r3.restore_arm(0x1000, 0x6806e1a8, 0x88c30000));
	NsPostMakeReadyJoin wrong_tcb = owned_resume(0x6806e1a4);
	assert(!wrong_tcb.restore_arm(0x2000, 0x6806e1a4, 0x807f0710));
	assert(wrong_tcb.restore_mode == NsPostMakeReadyJoin::NS_POST_MR_RESTORE_NONE &&
	       wrong_tcb.restore_stage == 0 && wrong_tcb.nonmatches == 1);
	NsPostMakeReadyJoin neighbor_lo = owned_resume(0x6806e19c);
	assert(!neighbor_lo.restore_arm(0x1000, 0x6806e19c, 0x8023010c));
	assert(neighbor_lo.restore_mismatch == 1 && neighbor_lo.restore_stage == 0);
	NsPostMakeReadyJoin neighbor_hi = owned_resume(0x6806e1ac);
	assert(!neighbor_hi.restore_arm(0x1000, 0x6806e1ac, 0x88c30000));
	assert(neighbor_hi.restore_mismatch == 1 && neighbor_hi.restore_stage == 0);
	NsPostMakeReadyJoin wrong_opcode = owned_resume(0x6806e1a8);
	assert(!wrong_opcode.restore_arm(0x1000, 0x6806e1a8, 0x88c30001));
	assert(wrong_opcode.restore_mismatch == 1 && wrong_opcode.restore_stage == 0 &&
	       wrong_opcode.restore_mode == NsPostMakeReadyJoin::NS_POST_MR_RESTORE_NONE);
	assert(ns_post_mr_family_admission(true, true, false, false) ==
	       NS_POST_MR_FAMILY_ADMIT_V0227);
	assert(ns_post_mr_family_admission(true, true, true, false) ==
	       NS_POST_MR_FAMILY_REFUSE);
	assert(ns_post_mr_family_admission(true, true, false, true) ==
	       NS_POST_MR_FAMILY_REFUSE);
	assert(ns_post_mr_family_admission(true, false, true, false) ==
	       NS_POST_MR_FAMILY_REFUSE);
	assert(ns_post_mr_family_admission(true, false, false, true) ==
	       NS_POST_MR_FAMILY_REFUSE);
	assert(ns_post_mr_family_admission(true, false, false, false) ==
	       NS_POST_MR_FAMILY_REFUSE);
	assert(ns_post_mr_family_admission(false, false, false, false) ==
	       NS_POST_MR_FAMILY_PENDING);
	assert(!ns_post_mr_should_install_stop(0x00f23ed8u, 0));
	assert(!ns_post_mr_should_install_stop(0x00f23ed8u, 0x00f23ed8u));
	assert(ns_post_mr_should_install_stop(0x00f23ed8u, 0x00f20000u));
	assert(ns_post_mr_forward_session_stop(0x1000u, 0x1004u));
	assert(!ns_post_mr_forward_session_stop(0x1004u, 0x1000u));
	assert(!ns_post_mr_forward_session_stop(0x1ffcu, 0x2000u));
	assert(!ns_post_mr_forward_session_stop(0x1000u, 0x1002u));
	assert(ns_post_mr_block_contains(0x1000u, 4u, 0x100cu));
	assert(!ns_post_mr_block_contains(0x1000u, 4u, 0x1010u));
	assert(!ns_post_mr_block_contains(0xfffffffcu, 2u, 0u));
	assert(ns_post_mr_block_contains(0xfffffffcu, 1u, 0xfffffffcu));
	assert(ns_post_mr_read_span_admissible(0x1000, 2));
	assert(ns_post_mr_read_span_admissible(0x1fff, 1));
	assert(ns_post_mr_read_span_admissible(0x1ffc, 4));
	assert(!ns_post_mr_read_span_admissible(0x1fff, 2));
	assert(!ns_post_mr_read_span_admissible(0x1ffe, 4));
	assert(!ns_post_mr_read_span_admissible(0xffffffffu, 2));
	assert(!ns_post_mr_read_span_admissible(0x1000, 3));
	assert(ns_post_mr_physical_span_admissible(0x2ffcu, 4));
	assert(!ns_post_mr_physical_span_admissible(0x2fffu, 2));
	assert(!ns_post_mr_physical_span_admissible(0xfffffffeu, 4));

	NsPostMakeReadySchedulePoll poll;
	memset(&poll, 0, sizeof(poll));
	assert(poll.record(0x00f18c28, 0x00f2391c, 0x10, 0));
	assert(poll.rows[0].seq == 1 && poll.rows[0].entry_pc == 0x00f18c28 &&
	       poll.rows[0].exit_pc == 0x00f2391c && poll.rows[0].spcflags == 0x10 &&
	       poll.rows[0].ee == 0);
	assert(poll.landmarks[1].count == 1 && poll.landmarks[1].first_seq == 1);
	assert(poll.landmarks[2].count == 1 && poll.landmarks[2].last_seq == 1);
	assert(poll.record(0x1234, 0x5678, 0x10, 0) &&
	       poll.total_polls == 2 && poll.count == 1);
	assert(poll.record(0x1238, 0x567c, 0x11, 0) && poll.count == 2);
	assert(poll.record(0x123c, 0x5680, 0x11, 0x40) && poll.count == 2);
	assert(poll.record(0x1240, 0x5684, 0x11, 0x8040) && poll.count == 3 &&
	       poll.rows[2].ee == 1);
	for (unsigned i = 3; i < NS_POST_MR_SCHEDULE_POLL_CAP; ++i)
		assert(poll.record(0x1000 + i * 4, 0x2000 + i * 4,
		                   (i & 1u) ? 1u : 2u, 0));
	assert(!poll.record(0x00f12cb0, 0, 0, 0));
	assert(poll.count == NS_POST_MR_SCHEDULE_POLL_CAP && poll.dropped == 1 &&
	       poll.total_polls == NS_POST_MR_SCHEDULE_POLL_CAP + 3u &&
	       poll.landmarks[3].count == 1 &&
	       poll.landmarks[3].first_seq == NS_POST_MR_SCHEDULE_POLL_CAP + 3u);
	NsPostMakeReadySchedulePoll hot_landmark;
	memset(&hot_landmark, 0, sizeof(hot_landmark));
	assert(hot_landmark.record(0x00f12cb0, 0x1110, 0x10, 0));
	assert(hot_landmark.record(0x00f12cb0, 0x2220, 0x10, 0));
	assert(hot_landmark.count == 1 && hot_landmark.total_polls == 2 &&
	       hot_landmark.landmarks[3].count == 2 &&
	       hot_landmark.landmarks[3].first_seq == 1 &&
	       hot_landmark.landmarks[3].last_seq == 2 &&
	       hot_landmark.landmarks[3].first_exit_pc == 0x1110 &&
	       hot_landmark.landmarks[3].last_exit_pc == 0x2220 &&
	       hot_landmark.landmarks[3].last_spcflags == 0x10);

	NsPostMakeReadyScCensus sc;
	assert(!sc.caller(false, true, 0x1000, 0x1000, 0x5000, 0x42,
	                  1, 0xffa80007, 0x6000, 0x7000));
	assert(!sc.caller(true, false, 0x1000, 0, 0x5000, 0x42,
	                  1, 0xffa80007, 0x6000, 0x7000));
	assert(sc.read_fail == 1);
	assert(!sc.caller(true, true, 0x1000, 0x2000, 0x5000, 0x42,
	                  1, 0xffa80007, 0x6000, 0x7000));
	assert(sc.wrong_current == 1);
	assert(sc.caller(true, true, 0x1000, 0x1000, 0x5000, 0x42,
	                 1, 0xffa80007, 0x6000, 0x7000));
	assert(sc.rows[0].generation == 1 && sc.rows[0].expected_srr0 == 0x5004);
	assert(sc.next_exact_pc() == 0x00f1aed0);
	assert(!sc.instruction(0x00f1aed0, true, 0x1000, 0x2000, 0x42, 0x5004));
	assert(sc.instruction(0x00f1aed0, true, 0x1000, 0x1000, 0x42, 0x5004));
	assert(sc.rows[0].selector_match == 1 && sc.next_exact_pc() == 0x00f1af04);
	assert(sc.rows[0].srr0_match == 1);
	assert(sc.instruction(0x00f1af04, true, 0x1000, 0x1000, 0x00f1b598, 0));
	assert(sc.next_exact_pc() == 0x00f1b598);
	assert(sc.instruction(0x00f1b598, true, 0x1000, 0x1000, 0, 0));
	assert(sc.history[0].actual_target == 0x00f1b598 && !sc.pending());
	assert(sc.complete_count() == 1 && sc.mismatch_count() == 0 &&
	       sc.invalid_count() == 0 && sc.incomplete_count() == 0);

	NsPostMakeReadyScCensus mismatch;
	assert(mismatch.caller(true, true, 0x1000, 0x1000, 0x8000, 0x43,
	                       0, 0, 0, 0));
	assert(!mismatch.instruction(0x00f1aed0, true, 0x1000, 0x1000, 0x42, 0x8004));
	assert(mismatch.unmatched_dispatch == 1 && mismatch.unknown_depth &&
	       mismatch.pending());

	NsPostMakeReadyScCensus srr0_mismatch;
	assert(srr0_mismatch.caller(true, true, 0x1000, 0x1000, 0x8100, 0x42,
	                            0, 0, 0, 0));
	assert(!srr0_mismatch.instruction(0x00f1aed0, true, 0x1000, 0x1000,
	                                  0x42, 0x8100));
	assert(srr0_mismatch.unmatched_dispatch == 1 && srr0_mismatch.pending());

	NsPostMakeReadyScCensus selector_85;
	assert(selector_85.caller(true, true, 0x1000, 0x1000, 0x8180, 0x85,
	                          0, 0, 0, 0));
	assert(selector_85.instruction(0x00f1aed0, true, 0x1000, 0x1000,
	                               0x85, 0x8184));
	assert(selector_85.rows[0].stage == NS_POST_MR_SC_DISPATCH &&
	       selector_85.next_exact_pc() == 0x00f1af04);
	NsPostMakeReadyScCensus selector_86;
	assert(selector_86.caller(true, true, 0x1000, 0x1000, 0x8190, 0x86,
	                          0, 0, 0, 0));
	assert(selector_86.invalid_caller_selector == 1 && !selector_86.pending());

	NsPostMakeReadyScCensus invalid;
	assert(invalid.caller(true, true, 0x1000, 0x1000, 0x8200, 0x42,
	                      0, 0, 0, 0));
	assert(invalid.instruction(0x00f1aed0, true, 0x1000, 0x1000, 0x42, 0x8204));
	assert(invalid.instruction(0x00f1af04, true, 0x1000, 0x1000, 3, 0));
	assert(invalid.target_invalid == 1 && !invalid.pending() &&
	       invalid.invalid_count() == 1);
	assert(ns_post_mr_sc_target_admitted(0x00f10000));
	assert(ns_post_mr_sc_target_admitted(0x00f29b3c));
	assert(!ns_post_mr_sc_target_admitted(0x00f0fffc));
	assert(!ns_post_mr_sc_target_admitted(0x00f29b40));
	assert(!ns_post_mr_sc_target_admitted(0x00f1b599));

	NsPostMakeReadyScCensus capped;
	for (unsigned i = 0; i < NS_POST_MR_SC_CAP; ++i)
		assert(capped.caller(true, true, 1, 1, 0x1000 + i * 4, i,
		                     i, i, i, i));
	assert(!capped.caller(true, true, 1, 1, 0x2000, 0, 0, 0, 0, 0));
	assert(capped.count == NS_POST_MR_SC_CAP && capped.active_overflow == 1 &&
	       capped.unknown_depth && capped.evicted_incomplete == 1);

	NsPostMakeReadyScCensus nested;
	assert(nested.caller(true, true, 1, 1, 0x3000, 0x10, 0, 0, 0, 0));
	assert(nested.caller(true, true, 1, 1, 0x4000, 0x11, 0, 0, 0, 0));
	assert(nested.instruction(0x00f1aed0, true, 1, 1, 0x11, 0x4004));
	assert(nested.instruction(0x00f1af04, true, 1, 1, 0x00f1b598, 0));
	assert(nested.instruction(0x00f1b598, true, 1, 1, 0, 0));
	assert(nested.instruction(0x00f1aed0, true, 1, 1, 0x10, 0x3004));
	assert(nested.instruction(0x00f1af04, true, 1, 1, 0x00f232f8, 0));
	assert(nested.instruction(0x00f232f8, true, 1, 1, 0, 0));
	assert(nested.count == 0 && nested.history_count == 2 &&
	       nested.complete_count() == 2 && !nested.unknown_depth);

	NsPostMakeReadyScCensus out_of_order;
	assert(out_of_order.caller(true, true, 1, 1, 0x3000, 0x10, 0, 0, 0, 0));
	assert(out_of_order.caller(true, true, 1, 1, 0x4000, 0x11, 0, 0, 0, 0));
	assert(!out_of_order.instruction(0x00f1aed0, true, 1, 1, 0x10, 0x3004));
	assert(out_of_order.order_violation == 1 && out_of_order.unknown_depth &&
	       out_of_order.count == 2);

	NsPostMakeReadyScCensus special;
	assert(special.caller(true, true, 1, 1, 0x5000, 0xfffffffdu, 0, 0, 0, 0));
	assert(special.caller(true, true, 1, 1, 0x5000, 0xfffffffeu, 0, 0, 0, 0));
	assert(special.caller(true, true, 1, 1, 0x5000, 0xffffffffu, 0, 0, 0, 0));
	assert(special.count == 0 && special.special_minus3 == 1 &&
	       special.special_minus2 == 1 && special.special_minus1 == 1);
	assert(special.special_seen_mask == 7 &&
	       special.special_samples[0].caller_selector == 0xfffffffdu &&
	       special.special_samples[2].expected_srr0 == 0x5004 &&
	       special.special_samples[2].stage == NS_POST_MR_SC_CALLER &&
	       special.next_generation == 0);

	NsPostMakeReadyScCensus failure_evicted;
	for (unsigned i = 0; i < NS_POST_MR_SC_CAP + 1u; ++i) {
		const uint32_t caller = 0x6000u + i * 4u;
		const uint32_t selector = i;
		assert(failure_evicted.caller(true, true, 1, 1, caller, selector,
		                              0, 0, 0, 0));
		assert(failure_evicted.instruction(0x00f1aed0, true, 1, 1,
		                                   selector, caller + 4u));
		assert(failure_evicted.instruction(0x00f1af04, true, 1, 1, 3, 0));
	}
	assert(failure_evicted.count == 0 &&
	       failure_evicted.history_count == NS_POST_MR_SC_CAP &&
	       failure_evicted.total_failed == NS_POST_MR_SC_CAP + 1u &&
	       failure_evicted.evicted_terminal == 1);

	NsPostMakeReadyJoin j;
	assert(j.stage == NS_POST_MR_IDLE);
	assert(!j.bind_provider(false, snap(1, 2)));
	assert(j.stage == NS_POST_MR_IDLE && j.nonmatches == 1);
	assert(j.bind_provider(true, snap(0x1000, 0x5000)));
	assert(j.stage == NS_POST_MR_AWAIT_UNREADY);

	/* Entry is pre-execution: require the exact dynamic return before a wake
	 * can advance. Wrong task/current/context/order remain non-destructive. */
	assert(!j.ready(0x9000, snap(0x1000, 0x5000), 0x00f1b5f0));
	assert(!j.unready(0x2000, snap(0x1000, 0x5000), 0x00f1aaaa));
	assert(!j.unready(0x1000, snap(0x2000, 0x5000), 0x00f1aaaa));
	NsPostMakeReadySnapshot wrong_context = snap(0x1000, 0x5004);
	wrong_context.context = 0x9000;
	assert(!j.unready(0x1000, wrong_context, 0x00f1aaaa));
	assert(j.unready(0x1000, snap(0x1000, 0x5000), 0x00f1aaaa));
	assert(!j.unready_returned(0x00f1aaae, snap(0x1000, 0x5004)));
	assert(!j.unready_returned(0x00f1aaaa, wrong_context));
	assert(j.unready_returned(0x00f1aaaa, snap(0x1000, 0x5004)));
	assert(j.stage == NS_POST_MR_AWAIT_READY);

	assert(!j.ready(0x9000, snap(0x2000, 0x6000), 0x00f1b5f0));
	assert(!j.ready(0x9000, wrong_context, 0x00f1b5f0));
	assert(j.ready(0x9000, snap(0x1000, 0x5004), 0x00f1b5f0));
	assert(j.ready_producer_tcb == 0x9000);
	assert(!j.oracle_direct());
	assert(!j.ready_returned(0x00f1b5f8, snap(0x1000, 0x5004)));
	assert(j.ready_returned(0x00f1b5f0, snap(0x1000, 0x5008)));
	assert(j.unready_returns == 1 && j.ready_returns == 1);

	assert(!j.legacy_census_dispatched(0x00f24394, wrong_context));
	assert(!j.legacy_census_dispatched(0x00f24394, snap(0x2000, 0x6000)));
	assert(!j.legacy_census_dispatched(0x00f24390, snap(0x1000, 0x5004)));
	assert(j.legacy_census_dispatched(0x00f24394, snap(0x1000, 0x5004)));
	/* The architectural SPRs at the exact pre-rfi seam, not CB fields, own the
	 * resume claim. Wrong task/order and replay never advance the transaction. */
	assert(!j.legacy_census_rfi(0x00f24520, 0x1000, snap(0x1000, 0x5008), 0x6806e1a0, 0xd032));
	assert(!j.legacy_census_rfi(0x00f24524, 0x2000, snap(0x1000, 0x5008), 0x6806e1a0, 0xd032));
	assert(!j.legacy_census_rfi(0x00f24524, 0x1000, wrong_context, 0x6806e1a0, 0xd032));
	assert(j.legacy_census_rfi(0x00f24524, 0x1000, snap(0x1000, 0x5008), 0x6806e1a4, 0xd032));
	assert(!j.legacy_census_rfi(0x00f24524, 0x1000, snap(0x1000, 0x5008), 0x6806e1a4, 0xd032));
	assert(j.legacy_census_resumed(0x6806e1a4, 0x1000));
	NsPostMakeReadyJoin next = j;
	assert(!j.consumed(0x2000, 0x68060000, 0x5000dfa2, 0xa00f, 0x000f));
	assert(j.consumed(0x1000, 0x68060000, 0x5000dfa2, 0xa00f, 0x000f));
	assert(j.stage == NS_POST_MR_COMPLETE && j.consumers == 1);
	assert(j.predicate_closed && j.predicate_close_liveness == 1);
	assert(j.trap_word == 0xa00f && j.trap_selector == 0x000f);
	assert(j.rfi_srr0 == 0x6806e1a4 && j.rfi_srr1 == 0xd032);
	assert(j.rfis == 1 && j.resumes == 1);
	assert(next.generation == 1);
	/* r24 at the RFI target is stale until the typed restore rail completes. */
	assert(!next.boundary(true, 0x1000, 0x6806e1a4, 0xdeadbeef,
	                      0x7000, 0xa999));
	assert(!next.next68k.valid && next.tail_seen == 0);
	NsPostMakeReadyJoin full = next;
	full.resume_pc = 0x6806e1a0;
	assert(full.restore_arm(0x1000, 0x6806e1a0, 0x8023010c));
	assert(full.restore_mode == NsPostMakeReadyJoin::NS_POST_MR_RESTORE_FULL_CONTEXT &&
	       full.restore_stage == 1);
	NsPostMakeReadyJoin post_r3 = next;
	post_r3.resume_pc = 0x6806e1a8;
	assert(post_r3.restore_arm(0x1000, 0x6806e1a8, 0x88c30000));
	assert(post_r3.restore_mode == NsPostMakeReadyJoin::NS_POST_MR_RESTORE_POST_R3);
	NsPostMakeReadyJoin unknown = next;
	assert(!unknown.restore_arm(0x1000, 0x6806e1a4, 0x807f0711));
	assert(unknown.restore_mode == NsPostMakeReadyJoin::NS_POST_MR_RESTORE_NONE &&
	       unknown.restore_stage == 0 && unknown.restore_mismatch == 1 &&
	       unknown.stage == NS_POST_MR_AWAIT_CONSUMER);
	assert(next.restore_arm(0x1000, 0x6806e1a4, 0x807f0710));
	assert(!next.restore_arm(0x1000, 0x6806e1a4, 0x807f0710)); /* immutable */
	assert(next.restore_stage == 1); /* exact e1a4 pair minted post-r1 mode */
	assert(!next.restore_bind(0x2000, 0x8000, 0x50001234));
	assert(next.restore_bind(0x1000, 0x9000, 0x50005678));
	assert(next.restore_r5 == 0x9000 && next.restore_saved_r24 == 0x50005678);
	assert(!next.restore_loaded(0x2000, 0x50001234));
	assert(!next.restore_loaded(0x1000, 0x50001234)); /* changed source cannot retire */
	next.restore_mismatch = 0;
	assert(next.restore_loaded(0x1000, 0x50005678));
	assert(next.restore_fetched(0x1000, 0xa123));
	assert(next.restore_branched(0x1000));
	assert(next.restore_target(0x1000));
	assert(!next.boundary(true, 0x2000, 0x6806cdd8, 0x50001234,
	                   0x7000, 0xa123));
	assert(next.switch_outs == 1 && next.scope_misses != 0);
	assert(next.boundary(true, 0x1000, 0x6806cdd8, 0x50001234,
	                  0x7000, 0xa123));
	assert(next.next68k.valid && next.next68k.generation == 1 &&
	       next.next68k.tcb == 0x1000 && next.next68k.context == 0x2000 &&
	       next.next68k.aline && next.next68k.selector == 0x0123);
	assert(next.switch_ins == 1 && next.tail_seen == 1 && next.tail[0].repeats == 1);
	assert(next.boundary(true, 0x1000, 0x6806cdd8, 0x50001234,
	                  0x7000, 0xa123));
	assert(next.tail_seen == 1 && next.tail[0].repeats == 2);
	for (unsigned i = 0; i < NsPostMakeReadyJoin::NS_POST_MR_TAIL_CAP + 2u; ++i)
		assert(next.boundary(true, 0x1000, 0x68060000u + i * 4u,
		                  0x50002000u + i * 2u, 0x7000, 0x4e71));
	assert(next.tail_seen == NsPostMakeReadyJoin::NS_POST_MR_TAIL_CAP + 3u);
	assert(next.tail_wraps == 3 && !next.tail[2].aline && next.tail[2].selector == 0);
	assert(!next.boundary(false, 0, 0x68060000, 0x5000, 0x7000, 0x4e71));
	assert(next.tail_drops == 1);

	NsPostMakeReadyJoin bad_resume;
	assert(bad_resume.bind_provider(true, snap(0x3000, 0x7000)));
	assert(bad_resume.unready(0x3000, snap(0x3000, 0x7000), 0x00f1aaaa));
	assert(bad_resume.unready_returned(0x00f1aaaa, snap(0x3000, 0x7004)));
	assert(bad_resume.ready(0x9000, snap(0x3000, 0x7004), 0x00f1bbbb));
	assert(bad_resume.ready_returned(0x00f1bbbb, snap(0x3000, 0x7004)));
	assert(bad_resume.legacy_census_dispatched(0x00f24394, snap(0x3000, 0x7004)));
	assert(bad_resume.legacy_census_rfi(0x00f24524, 0x3000, snap(0x3000, 0x7004), 0x6806e1a0, 0xd032));
	NsPostMakeReadyJoin wrong_resume_current = bad_resume;
	assert(!wrong_resume_current.legacy_census_resumed(0x6806e1a0, 0x4000));
	assert(wrong_resume_current.stage == NS_POST_MR_FAILED);
	assert(!bad_resume.legacy_census_resumed(0x6806e1a4, 0x3000));
	assert(bad_resume.stage == NS_POST_MR_FAILED && bad_resume.resumes == 0);
	assert(!bad_resume.legacy_census_resumed(0x6806e1a0, 0x3000)); /* failed replay */

	NsPostMakeReadyJoin wrong_resume_task;
	assert(!wrong_resume_task.legacy_census_resumed(0x6806e1a0, 0x3000)); /* out of order */
	assert(wrong_resume_task.stage == NS_POST_MR_FAILED);

	/* Cap one retains the provider identity, not a scheduling-dependent wake. */
	assert(!j.bind_provider(true, snap(0x3000, 0x7000)));
	assert(j.drops == 1);
	assert(j.provider.tcb == 0x1000 && j.stage == NS_POST_MR_COMPLETE);
	NsPostMakeReadyJoin in_flight;
	assert(in_flight.bind_provider(true, snap(0x3000, 0x7000)));
	assert(!in_flight.bind_provider(true, snap(0x4000, 0x8000)));
	assert(in_flight.provider.tcb == 0x3000);
	assert(in_flight.drops == 1);

	/* Predicate rows are an independently capped, pre-execution side ledger.
	 * They require the already-bound provider/current but neither advance nor
	 * select the main conservation stage. */
	NsPostMakeReadyJoin predicate;
	assert(!predicate.predicate_active());
	assert(!predicate.predicate_record(0x00f1b598, true, 0x5000, 1, 2, 3,
	                                   1, true, 4, true));
	assert(strcmp(ns_post_mr_predicate_class(0, 0, false, 0, true),
	              "UNMEASURED-PRE-BIND") == 0);
	assert(predicate.bind_provider(true, snap(0x5000, 0x9000)));
	assert(predicate.predicate_active());
	assert(strcmp(ns_post_mr_predicate_class(1, 0, false, 0, true),
	              "UNMEASURED-NO-WINDOW") == 0);
	assert(strcmp(ns_post_mr_predicate_class(1, 0, true, 0, true),
	              "UNMEASURED-NO-WINDOW") == 0);
	assert(strcmp(ns_post_mr_predicate_class(1, 1u, false, 0, false),
	              "MEASURED-DIRECT") == 0);
	assert(ns_post_mr_next_predicate_pc(0x00f1b590, 0) == 0x00f1b598);
	assert(ns_post_mr_next_predicate_pc(0x00f1b598, 1u << 0) == 0x00f1b5b4);
	assert(ns_post_mr_next_predicate_pc(0x00f1b5f8, 0) == 0);
	assert(!predicate.predicate_record(0x00f1b598, false, 0, 1, 2, 3,
	                                    0, false, 0, false));
	assert(predicate.predicate_read_fail == 1 &&
	       predicate.predicate_wrong_current == 0);
	assert(!predicate.predicate_record(0x00f1b598, true, 0x6000, 1, 2, 3,
	                                    1, true, 4, true));
	assert(predicate.predicate_wrong_current == 1 &&
	       predicate.predicate_seen_mask == 0);
	assert(predicate.predicate_record(0x00f1b598, true, 0x5000,
	                                   0x1111, 0x2222, 0x5000,
	                                   1, true, 0x3333, true));
	assert(predicate.stage == NS_POST_MR_AWAIT_UNREADY);
	assert(predicate.predicate[0].priority == 1 &&
	       predicate.predicate[0].priority_valid == 1);
	/* Cap one retains the prewrite image even if a later observation differs. */
	assert(!predicate.predicate_record(0x00f1b598, true, 0x5000,
	                                    0xaaaa, 0xbbbb, 0x5000,
	                                    2, true, 0xcccc, true));
	assert(predicate.predicate_drops == 1 &&
	       predicate.predicate[0].priority == 1);
	assert(predicate.predicate_record(0x00f1b5b4, true, 0x5000,
	                                   1, 2, 0x6000, 0, false, 0, true));
	assert(predicate.predicate_identity_mismatch == 1);
	assert(predicate.predicate_read_fail == 2);
	/* The generic scheduler path is alternate-path liveness. QEMU later reaches
	 * direct requeue after many such suspensions, so ownership remains open. */
	assert(predicate.unready(0x5000, snap(0x5000, 0x9000), 0x00f23308));
	assert(!predicate.predicate_closed && predicate.predicate_active());
	assert(predicate.predicate_close_liveness == 0);
	NsPostMakeReadyJoin generic_window;
	assert(generic_window.bind_provider(true, snap(0x7000, 0xa000)));
	assert(generic_window.predicate_record(0x00f232f8, true, 0x7000,
	                                       1, 2, 0x7000, 1, true, 4, true));
	assert(generic_window.predicate_record(0x00f23304, true, 0x7000,
	                                       1, 2, 0x7000, 1, true, 4, true));
	assert(generic_window.unready(0x7000, snap(0x7000, 0xa000), 0x00f23308));
	assert(!generic_window.predicate_closed && generic_window.predicate_active());
	assert(strcmp(ns_post_mr_predicate_class(generic_window.provider_seen,
	              generic_window.predicate_seen_mask,
	              generic_window.predicate_closed != 0,
	              generic_window.predicate_close_liveness, false),
	              "UNMEASURED-NO-WINDOW") == 0);
	assert(strcmp(ns_post_mr_predicate_class(generic_window.provider_seen,
	              generic_window.predicate_seen_mask,
	              generic_window.predicate_closed != 0,
	              generic_window.predicate_close_liveness, true),
	              "MEASURED-GENERIC-NO-DIRECT") == 0);

	NsPostMakeReadyJoin direct;
	assert(direct.bind_provider(true, snap(0x5000, 0x9000)));
	/* `bl` at f1b5ec/f1b5f8 writes the following instruction into LR. */
	assert(direct.predicate_record(0x00f1b5ec, true, 0x5000,
	                               1, 2, 0x5000, 1, true, 4, true));
	assert(direct.unready(0x5000, snap(0x5000, 0x9000), 0x00f1b5f0));
	assert(!direct.predicate_closed);
	assert(direct.unready_returned(0x00f1b5f0, snap(0x5000, 0x9004)));
	assert(direct.predicate_record(0x00f1b5f8, true, 0x5000,
	                               1, 2, 0x5000, 2, true, 4, true));
	assert(direct.predicate_closed && direct.predicate_close_liveness == 1);
	assert(direct.ready(0x5000, snap(0x5000, 0x9004), 0x00f1b5fc));
	assert(direct.predicate_closed);
	assert(direct.oracle_direct());
	direct.ready_producer_tcb = 0x6000;
	assert(!direct.oracle_direct());

	NsAsyncDeliveryCapture async;
	assert(async.poll() == 0 && !async.armed);
	async.configure(); async.authenticate(false);
	assert(async.poll() == 0);
	async.authenticate(true);
	const uint64_t poll1 = async.poll();
	assert(poll1 == 1);
	async.record(poll1, NS_ASYNC_DELIVERY_PROMOTION, 0x1000, 0x1000,
	             0x8000, 1, 4, 8, true, false, false,
	             NS_ASYNC_DELIVERY_NONE, true, false, false);
	assert(async.count == 1 && async.events == 1 && async.monotonic);
	async.record(poll1, NS_ASYNC_DELIVERY_ARBITRATION, 0x1000, 0x900,
	             0x8000, 1, 8, 0, true, false, false,
	             NS_ASYNC_DELIVERY_DEC, false, false, false);
	assert(async.rows[1].chosen == NS_ASYNC_DELIVERY_DEC && async.count == 2);
	for (unsigned i = async.count; i < NS_ASYNC_DELIVERY_CAPTURE_CAP; ++i)
		async.record(++async.polls, NS_ASYNC_DELIVERY_PROMOTION, 0, 0, 0, 1,
		             0, 0, false, false, false, 0, false, false, false);
	async.record(++async.polls, NS_ASYNC_DELIVERY_PROMOTION, 0, 0, 0, 1,
	             0, 0, false, false, false, 0, false, false, false);
	assert(async.count == NS_ASYNC_DELIVERY_CAPTURE_CAP && async.overflow && async.dropped == 1);

	puts("post-makeready-join-state: PASS");
	return 0;
}
