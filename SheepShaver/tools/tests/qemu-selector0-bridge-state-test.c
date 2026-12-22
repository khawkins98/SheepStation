#include "qemu-selector0-bridge-state.h"
#include <assert.h>

static void through(struct NsQemuSelector0Bridge *s) {
    assert(ns_qs0b_pending_owner(s));
    assert(ns_qs0b_commit_pending_entry(s, 0x00f18640, 0x7d084378,
                                         0x6806da60, 0));
    assert(ns_qs0b_step(s, 0x00f18c28, 0x4800acf5));
    assert(ns_qs0b_step(s, 0x00f18c2c, 0x4bfffb90));
    assert(ns_qs0b_step(s, 0x00f187bc, 0x38600000));
    assert(ns_qs0b_step(s, 0x00f187c0, 0x48000008));
    assert(ns_qs0b_step(s, 0x00f187c8, 0x7d1042a6));
    assert(ns_qs0b_step(s, 0x00f18800, 0x4bffa4b0));
}

int main(void) {
    struct NsQemuSelector0Bridge s = {0}; through(&s);
    assert(ns_qs0b_retire(&s, 0x6806da60, 0x2c03ffff, 0));
    assert(s.stage == NS_QS0B_DONE && s.steps == 6 && s.retires == 1);
    s = (struct NsQemuSelector0Bridge){0};
    assert(!ns_qs0b_commit_pending_entry(&s, 0x00f18640, 0x7d084378,
                                          0x6806da60, 0));
    assert(s.stage == NS_QS0B_IDLE && s.rejects == 0); /* no candidate is inert */
    assert(ns_qs0b_pending_owner(&s)); assert(!ns_qs0b_pending_owner(&s));
    assert(s.reject_reason == NS_QS0B_REJECT_PENDING_DUPLICATE && !s.pending);
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_pending_owner(&s));
    ++s.pending_generation;
    assert(!ns_qs0b_commit_pending_entry(&s, 0x00f18640, 0x7d084378,
                                          0x6806da60, 0));
    assert(s.reject_reason == NS_QS0B_REJECT_PENDING_GENERATION && !s.pending);
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_pending_owner(&s));
    assert(!ns_qs0b_commit_pending_entry(&s, 0x00f18640, 0x7d084378,
                                          0x6806da60, 1));
    assert(s.reject_reason == NS_QS0B_REJECT_SELECTOR_R3 && !s.pending);
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_pending_owner(&s));
    assert(!ns_qs0b_commit_pending_entry(&s, 0x00f18640, 0x80e106ac,
                                          0x6806da60, 0));
    assert(s.reject_reason == NS_QS0B_REJECT_ENTRY_WORD && !s.pending);
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_pending_owner(&s));
    assert(!ns_qs0b_commit_pending_entry(&s, 0x00f18640, 0x7d084378,
                                          0x6806da64, 0));
    assert(s.reject_reason == NS_QS0B_REJECT_ENTRY_R10 && !s.pending);
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_pending_owner(&s));
    assert(!ns_qs0b_unavailable(&s, NS_QS0B_UNAVAIL_ENTRY_R3_REGISTER, 0));
    assert(!s.pending && s.unavailable == 1 && s.rejects == 0);
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_pending_owner(&s));
    assert(!ns_qs0b_freeze(&s, NS_QS0B_UNAVAILABLE));
    assert(!s.pending && s.stage == NS_QS0B_UNAVAILABLE &&
           s.unavailable == 1 && s.rejects == 0);
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_arm(&s));
    assert(!ns_qs0b_entry(&s, 0x00f18640, 0x80e106ac, 0x6806da60));
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_arm(&s));
    assert(!ns_qs0b_entry(&s, 0x00f18640, 0x7d084378, 0x6806da64));
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_arm(&s));
    assert(ns_qs0b_entry(&s, 0x00f18640, 0x7d084378, 0x6806da60));
    assert(!ns_qs0b_step(&s, 0x00f18c2c, 0x4bfffb90));
    s = (struct NsQemuSelector0Bridge){0}; assert(ns_qs0b_arm(&s));
    assert(ns_qs0b_entry(&s, 0x00f18640, 0x7d084378, 0x6806da60));
    assert(ns_qs0b_step(&s, 0x00f18c28, 0x4800acf5));
    assert(ns_qs0b_step(&s, 0x00f18c2c, 0x4bfffb90));
    assert(ns_qs0b_step(&s, 0x00f187bc, 0x38600000));
    assert(!ns_qs0b_step(&s, 0x00f187c8, 0x7d1042a6)); /* omitted c0 */
    s = (struct NsQemuSelector0Bridge){0}; through(&s);
    assert(!ns_qs0b_retire(&s, 0x6806da64, 0x2c03ffff, 0));
    s = (struct NsQemuSelector0Bridge){0}; through(&s);
    assert(!ns_qs0b_retire(&s, 0x6806da60, 0x60000000, 0));
    s = (struct NsQemuSelector0Bridge){0}; through(&s);
    assert(!ns_qs0b_retire(&s, 0x6806da60, 0x2c03ffff, 1));
    unsigned frozen = s.rejects; assert(!ns_qs0b_retire(&s, 0, 0, 0)); assert(s.rejects == frozen);
    s = (struct NsQemuSelector0Bridge){0}; assert(!ns_qs0b_freeze(&s, NS_QS0B_UNAVAILABLE));
    assert(s.stage == NS_QS0B_UNAVAILABLE && s.unavailable == 1);
    s = (struct NsQemuSelector0Bridge){0};
    assert(!ns_qs0b_unavailable(&s, NS_QS0B_UNAVAIL_A2_PROVIDER_FIELD, 3));
    assert(s.unavailable_reason == NS_QS0B_UNAVAIL_A2_PROVIDER_FIELD);
    assert(s.unavailable_reason_index == 3);
    for (unsigned reason = NS_QS0B_UNAVAIL_SERVICES_CELL;
         reason <= NS_QS0B_UNAVAIL_R3_REGISTER; ++reason) {
        s = (struct NsQemuSelector0Bridge){0};
        assert(!ns_qs0b_unavailable(&s, (enum NsQemuSelector0UnavailableReason)reason, 7));
        assert(s.unavailable == 1 && s.unavailable_reason == reason);
        assert(!ns_qs0b_unavailable(&s, NS_QS0B_UNAVAIL_R3_REGISTER, 9));
        assert(s.unavailable == 1 && s.unavailable_reason == reason &&
               s.unavailable_reason_index == 7);
    }
    for (unsigned reason = NS_QS0B_REJECT_CHAIN_OPCODE;
         reason <= NS_QS0B_REJECT_STATE_CONTRACT; ++reason) {
        s = (struct NsQemuSelector0Bridge){0};
        assert(!ns_qs0b_reject(&s, (enum NsQemuSelector0RejectReason)reason, 7));
        assert(s.rejects == 1 && s.unavailable == 0 && s.reject_reason == reason);
        assert(!ns_qs0b_reject(&s, NS_QS0B_REJECT_RETIRE_RESULT, 9));
        assert(!ns_qs0b_unavailable(&s, NS_QS0B_UNAVAIL_R3_REGISTER, 9));
        assert(s.rejects == 1 && s.unavailable == 0 && s.reject_reason == reason &&
               s.reject_reason_index == 7);
    }
    return 0;
}
