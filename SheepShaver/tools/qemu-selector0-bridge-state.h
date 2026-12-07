#ifndef NEWSHEEP_QEMU_SELECTOR0_BRIDGE_STATE_H
#define NEWSHEEP_QEMU_SELECTOR0_BRIDGE_STATE_H

#include <stdint.h>

enum NsQemuSelector0BridgeStage {
    NS_QS0B_IDLE, NS_QS0B_ARMED, NS_QS0B_ENTRY,
    NS_QS0B_F18C28, NS_QS0B_F18C2C, NS_QS0B_F187BC, NS_QS0B_F187C0,
    NS_QS0B_F187C8,
    NS_QS0B_F18800, NS_QS0B_DONE, NS_QS0B_REJECT, NS_QS0B_UNAVAILABLE
};

enum NsQemuSelector0UnavailableReason {
    NS_QS0B_UNAVAIL_NONE, NS_QS0B_UNAVAIL_SERVICES_CELL,
    NS_QS0B_UNAVAIL_PROVIDER_CELL, NS_QS0B_UNAVAIL_A2_REGISTER,
    NS_QS0B_UNAVAIL_A2_PROVIDER_FIELD, NS_QS0B_UNAVAIL_SP_REGISTER,
    NS_QS0B_UNAVAIL_PROVIDER_PREFIX, NS_QS0B_UNAVAIL_WRAPPER_WORD,
    NS_QS0B_UNAVAIL_WRAPPER_REGISTERS, NS_QS0B_UNAVAIL_WRAPPER_STACK,
    NS_QS0B_UNAVAIL_ENTRY_WORD, NS_QS0B_UNAVAIL_R10_REGISTER,
    NS_QS0B_UNAVAIL_ENTRY_R3_REGISTER,
    NS_QS0B_UNAVAIL_NK_WORD, NS_QS0B_UNAVAIL_RETIRE_WORD,
    NS_QS0B_UNAVAIL_R3_REGISTER
};

enum NsQemuSelector0RejectReason {
    NS_QS0B_REJECT_NONE, NS_QS0B_REJECT_CHAIN_OPCODE,
    NS_QS0B_REJECT_PROVIDER_RELATION, NS_QS0B_REJECT_PROVIDER_PREFIX,
    NS_QS0B_REJECT_WRAPPER_CALL, NS_QS0B_REJECT_WRAPPER_WORD,
    NS_QS0B_REJECT_SELECTOR_R3, NS_QS0B_REJECT_STACK_BUFFER,
    NS_QS0B_REJECT_STACK_COUNT, NS_QS0B_REJECT_ARM_STATE,
    NS_QS0B_REJECT_ENTRY_STATE, NS_QS0B_REJECT_ENTRY_PC,
    NS_QS0B_REJECT_ENTRY_WORD, NS_QS0B_REJECT_ENTRY_R10,
    NS_QS0B_REJECT_LANDMARK_STATE, NS_QS0B_REJECT_LANDMARK_PC,
    NS_QS0B_REJECT_LANDMARK_WORD, NS_QS0B_REJECT_RETIRE_STATE,
    NS_QS0B_REJECT_RETIRE_PC, NS_QS0B_REJECT_RETIRE_WORD,
    NS_QS0B_REJECT_RETIRE_RESULT, NS_QS0B_REJECT_PENDING_DUPLICATE,
    NS_QS0B_REJECT_PENDING_GENERATION, NS_QS0B_REJECT_STATE_CONTRACT
};

struct NsQemuSelector0Bridge {
    enum NsQemuSelector0BridgeStage stage;
    uint32_t generation, pending_generation, continuation, result;
    enum NsQemuSelector0UnavailableReason unavailable_reason;
    unsigned unavailable_reason_index;
    enum NsQemuSelector0RejectReason reject_reason;
    unsigned reject_reason_index;
    unsigned pending, candidates, arms, entries, steps, retires, rejects, unavailable;
};

static inline int ns_qs0b_reject(struct NsQemuSelector0Bridge *s,
                                 enum NsQemuSelector0RejectReason reason,
                                 unsigned index)
{
    if (s->stage == NS_QS0B_REJECT || s->stage == NS_QS0B_UNAVAILABLE) return 0;
    s->reject_reason = reason;
    s->reject_reason_index = index;
    s->pending = 0; s->stage = NS_QS0B_REJECT; ++s->rejects; return 0;
}

static inline int ns_qs0b_unavailable(struct NsQemuSelector0Bridge *s,
                                      enum NsQemuSelector0UnavailableReason reason,
                                      unsigned index)
{
    if (s->stage == NS_QS0B_REJECT || s->stage == NS_QS0B_UNAVAILABLE) return 0;
    s->unavailable_reason = reason;
    s->unavailable_reason_index = index;
    s->pending = 0; s->stage = NS_QS0B_UNAVAILABLE; ++s->unavailable; return 0;
}

static inline int ns_qs0b_pending_owner(struct NsQemuSelector0Bridge *s)
{
    if (s->stage != NS_QS0B_IDLE)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ARM_STATE, 0);
    if (s->pending)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_PENDING_DUPLICATE, 0);
    s->pending_generation = s->generation + 1u;
    s->pending = 1; ++s->candidates; return 1;
}

static inline int ns_qs0b_commit_pending_entry(struct NsQemuSelector0Bridge *s,
                                                uint32_t pc, uint32_t word,
                                                uint32_t r10, uint32_t r3)
{
    /* A native callback can execute for unrelated traffic because its address is
     * registered unconditionally.  Without an owned wrapper candidate it is inert. */
    if (!s->pending) return 0;
    if (s->stage != NS_QS0B_IDLE)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_STATE, 0);
    if (s->pending_generation != s->generation + 1u)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_PENDING_GENERATION, 0);
    if (pc != 0x00f18640u)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_PC, 0);
    if (word != 0x7d084378u)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_WORD, 0);
    if (r10 != 0x6806da60u)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_R10, 0);
    if (r3 != 0)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_SELECTOR_R3, 0);
    s->generation = s->pending_generation; s->pending = 0;
    s->continuation = r10; s->stage = NS_QS0B_ENTRY;
    ++s->arms; ++s->entries; return 1;
}

static inline int ns_qs0b_freeze(struct NsQemuSelector0Bridge *s,
                                 enum NsQemuSelector0BridgeStage terminal)
{
    if (s->stage == NS_QS0B_REJECT || s->stage == NS_QS0B_UNAVAILABLE) return 0;
    if (terminal == NS_QS0B_REJECT)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_STATE_CONTRACT, 0);
    s->pending = 0; s->stage = terminal;
    { s->unavailable_reason = NS_QS0B_UNAVAIL_NONE;
           s->unavailable_reason_index = 0; ++s->unavailable; }
    return 0;
}

static inline int ns_qs0b_arm(struct NsQemuSelector0Bridge *s)
{
    if (s->stage != NS_QS0B_IDLE) return ns_qs0b_reject(s, NS_QS0B_REJECT_ARM_STATE, 0);
    s->stage = NS_QS0B_ARMED; ++s->generation; ++s->arms; return 1;
}

static inline int ns_qs0b_entry(struct NsQemuSelector0Bridge *s,
                                uint32_t pc, uint32_t word, uint32_t r10)
{
    if (s->stage != NS_QS0B_ARMED)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_STATE, 0);
    if (pc != 0x00f18640u)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_PC, 0);
    if (word != 0x7d084378u)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_WORD, 0);
    if (r10 != 0x6806da60u)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_ENTRY_R10, 0);
    s->continuation = r10; s->stage = NS_QS0B_ENTRY; ++s->entries; return 1;
}

static inline int ns_qs0b_step(struct NsQemuSelector0Bridge *s,
                               uint32_t pc, uint32_t word)
{
    static const uint32_t pcs[] = {0x00f18c28u, 0x00f18c2cu, 0x00f187bcu,
        0x00f187c0u, 0x00f187c8u, 0x00f18800u};
    static const uint32_t words[] = {0x4800acf5u, 0x4bfffb90u, 0x38600000u,
        0x48000008u, 0x7d1042a6u, 0x4bffa4b0u};
    if (s->stage < NS_QS0B_ENTRY || s->stage > NS_QS0B_F187C8)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_LANDMARK_STATE, 0);
    const unsigned index = (unsigned)s->stage - (unsigned)NS_QS0B_ENTRY;
    if (pc != pcs[index])
        return ns_qs0b_reject(s, NS_QS0B_REJECT_LANDMARK_PC, index);
    if (word != words[index])
        return ns_qs0b_reject(s, NS_QS0B_REJECT_LANDMARK_WORD, index);
    s->stage = (enum NsQemuSelector0BridgeStage)((unsigned)s->stage + 1u);
    ++s->steps; return 1;
}

static inline int ns_qs0b_retire(struct NsQemuSelector0Bridge *s,
                                 uint32_t pc, uint32_t word, uint32_t r3)
{
    if (s->stage != NS_QS0B_F18800)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_RETIRE_STATE, 0);
    if (pc != s->continuation)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_RETIRE_PC, 0);
    if (word != 0x2c03ffffu)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_RETIRE_WORD, 0);
    if (r3 != 0)
        return ns_qs0b_reject(s, NS_QS0B_REJECT_RETIRE_RESULT, 0);
    s->result = r3; s->pending = 0; s->stage = NS_QS0B_DONE; ++s->retires; return 1;
}

#endif
