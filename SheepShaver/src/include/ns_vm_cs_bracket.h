/*
 * ns_vm_cs_bracket.h -- bounded chronology of ptch 420's VM critical-section
 * acquire/release selector pair (#1166).
 *
 * This is observation only.  It records r24 (the fetched 68k leader + 2), the
 * active DR A7, and the most recent exception path landmarks.  It never writes
 * guest memory, acknowledges an interrupt, or changes dispatch state.  The
 * payload base is run-local and must agree when derived independently from
 * [$1804]-0x6a6e and [$0570]-0x4ba8; disagreement leaves the probe unarmed.
 *
 * A fixed ring preserves recent nested generations.  The outermost open
 * generation is pinned separately, because a long worker can remain open while
 * more than CAP interrupt callbacks pair normally; allowing the ring to evict
 * that outer acquire fabricates which later generation is unmatched.
 */
#ifndef NS_VM_CS_BRACKET_H
#define NS_VM_CS_BRACKET_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace ns_vm_cs_bracket {

enum {
    BASECELL_A = 0x1804, BASEDELTA_A = 0x6a6e,
    BASECELL_B = 0x0570, BASEDELTA_B = 0x4ba8,
    STUB_FIRST = 0x46a2, STUB_STRIDE = 6, NSTUB = 64,
    SELECT_COMMON_R24 = 0x4f98, /* +4f96 cmpi.l leader, r24=leader+2 */
    RELEASE_BODY_R24 = 0x3b4c,  /* +3b4a selector-1 body leader + 2 */
    ACQUIRE_BODY_R24 = 0x3aec,  /* +3aea selector-0 body leader + 2 */
    WORKER_ACQUIRE_CALL_R24 = 0x2ec0, /* +2ebe jsr +3aea, leader + 2 */
    CALLBACK_ACQUIRE_CALL_R24 = 0x4fac, /* +4faa jsr +3aea, leader + 2 */
    CAP = 64
};

enum AcquireSource { SOURCE_UNKNOWN = 0, SOURCE_WORKER = 1, SOURCE_CALLBACK = 2 };

typedef int (*Read32)(uint32_t, uint32_t *);

struct Provenance {
    int vec;
    uint32_t stub_r24;
    uint64_t serial;
    bool l2_entry, exit_pass, drain_call, fe01, drain_return, rte;
};

struct Generation {
    uint64_t id;
    uint64_t release_serial;
    uint32_t acquire_a7, release_a7;
    int depth_before, depth_after_acquire, depth_after_release;
    Provenance pred;
    Provenance post;
    AcquireSource source;
    bool released;
};

class Bracket {
public:
    Bracket() { reset(); }
    void reset() {
        memset(this, 0, sizeof *this);
        pred_.vec = -1;
        depth_ = 0;
    }
    bool derive(Read32 rd) {
        uint32_t a = 0, b = 0;
        ++derive_tries_;
        if (!rd || !rd(BASECELL_A, &a) || !rd(BASECELL_B, &b) ||
            a < BASEDELTA_A || b < BASEDELTA_B) return false;
        base_a_ = a - BASEDELTA_A; base_b_ = b - BASEDELTA_B;
        agree_ = base_a_ != 0 && base_a_ == base_b_;
        if (agree_) { base_ = base_a_; armed_ = true; }
        return armed_;
    }
    bool armed() const { return armed_; }
    uint32_t base() const { return base_; }
    const Generation *generation(uint64_t id) const {
        if (pin_valid_ && pinned_.id == id) return &pinned_;
        for (unsigned n = 0; n < count_; ++n) {
            const Generation &g = ring_[(start_ + n) % CAP];
            if (g.id == id) return &g;
        }
        return 0;
    }

    void observe(uint32_t r24, uint32_t a7) {
        ++raw_;
        if (!armed_ || (have_prev_ && prev_ == r24)) return;
        const uint32_t prior = have_prev_ ? prev_ : 0;
        have_prev_ = true; prev_ = r24; ++live_;
        const uint32_t off = r24 - base_;
        if (off >= STUB_FIRST + 2 && off < STUB_FIRST + 2 + NSTUB * STUB_STRIDE &&
            ((off - STUB_FIRST - 2) % STUB_STRIDE) == 0) {
            pred_ = Provenance(); pred_.vec = (off - STUB_FIRST - 2) / STUB_STRIDE;
            pred_.stub_r24 = r24; pred_.serial = live_;
        }
        if (r24 == 0x5000ec5au) mark(&Provenance::l2_entry);
        if (r24 == 0x5000ee5au) mark(&Provenance::exit_pass);
        if (r24 == 0x5000ee90u) mark(&Provenance::drain_call);
        if (r24 == 0x00085ee2u) mark(&Provenance::fe01);
        if (r24 == 0x5000ee92u) mark(&Provenance::drain_return); /* 5000ee90 continuation */
        if (r24 == 0x5000eecau) mark_rte();                     /* 5000eec8 rte leader */
        if (off == SELECT_COMMON_R24) ++common_;
        if (off == ACQUIRE_BODY_R24) acquire(a7, prior);
        if (off == RELEASE_BODY_R24) release(a7);
    }

    void report(FILE *f) const {
        if (!f) return;
        fprintf(f, "[VMCS] armed=%u base=0x%08x sources=0x%08x/0x%08x agree=%u derive_tries=%llu raw=%llu live=%llu\n",
            armed_ ? 1u : 0u, base_, base_a_, base_b_, agree_ ? 1u : 0u,
            (unsigned long long)derive_tries_, (unsigned long long)raw_,
            (unsigned long long)live_);
        if (!armed_) { fprintf(f, "[VMCS] NON-MEASUREMENT: run-local payload base never authenticated\n"); return; }
        fprintf(f, "[VMCS] CONTROL selector-common=%llu acquire=%llu release=%llu generations=%llu retained=%u overwritten=%llu depth=%d underflow=%llu release_for_unretained_open=%llu\n",
            (unsigned long long)common_, (unsigned long long)acquires_,
            (unsigned long long)releases_, (unsigned long long)next_id_, count_,
            (unsigned long long)overwritten_, depth_, (unsigned long long)underflow_,
            (unsigned long long)unretained_open_);
        if (!live_ || !acquires_) {
            fprintf(f, "[VMCS] NON-MEASUREMENT: dispatch lane or acquire-body liveness missing\n"); return;
        }
        if (!common_)
            fprintf(f, "[VMCS] CALLBACK-LANE NON-MEASUREMENT: selector-common=0; "
                       "direct-worker bracket evidence remains valid\n");
        const Generation *lm = 0, *fu = pin_valid_ && !pinned_.released ? &pinned_ : 0;
        for (unsigned n = 0; n < count_; ++n) {
            const Generation &g = ring_[(start_ + n) % CAP];
            if (g.released && (!lm || g.release_serial > lm->release_serial)) lm = &g;
            else if (!g.released && !fu) fu = &g;
        }
        print_gen(f, "LAST-MATCHED", lm);
        print_gen(f, "FIRST-UNMATCHED-PINNED-OR-RETAINED", fu);
        if (overwritten_)
            fprintf(f, "[VMCS] OVERFLOW: %llu older generations overwritten; retained absence is not evidence\n",
                (unsigned long long)overwritten_);
    }

private:
    void acquire(uint32_t a7, uint32_t prior_r24) {
        ++acquires_; Generation g; memset(&g, 0, sizeof g);
        g.id = ++next_id_; g.acquire_a7 = a7; g.depth_before = depth_;
        const uint32_t prior_off = prior_r24 - base_;
        g.source = prior_off == WORKER_ACQUIRE_CALL_R24 ? SOURCE_WORKER :
            (prior_off == CALLBACK_ACQUIRE_CALL_R24 ? SOURCE_CALLBACK : SOURCE_UNKNOWN);
        g.depth_after_acquire = ++depth_; g.pred = pred_;
        g.post.vec = -1;
        if (g.depth_before == 0) { pinned_ = g; pin_valid_ = true; }
        unsigned pos;
        if (count_ < CAP) { pos = (start_ + count_) % CAP; ++count_; }
        else {
            pos = start_;
            if (have_last_closed_ && !last_closed_pin_ && last_closed_pos_ == pos)
                have_last_closed_ = false;
            start_ = (start_ + 1) % CAP; ++overwritten_;
        }
        ring_[pos] = g;
    }
    void release(uint32_t a7) {
        ++releases_;
        if (depth_ <= 0) { ++underflow_; return; }
        const int before = depth_--;
        Generation *g = 0;
        if (before == 1 && pin_valid_ && !pinned_.released)
            g = &pinned_;
        else {
            g = newest_open(false);
            if (!g) { ++unretained_open_; return; }
        }
        g->released = true; g->release_a7 = a7; g->depth_after_release = depth_;
        g->release_serial = live_;
        Generation *copy = ring_generation(g->id);
        if (copy && copy != g) *copy = *g;
        if (g == &pinned_) { last_closed_pin_ = true; have_last_closed_ = true; }
        else { last_closed_pos_ = (unsigned)(g - ring_); last_closed_pin_ = false; have_last_closed_ = true; }
    }
    Generation *ring_generation(uint64_t id) {
        for (unsigned n = 0; n < count_; ++n) {
            Generation &g = ring_[(start_ + n) % CAP];
            if (g.id == id) return &g;
        }
        return 0;
    }
    Generation *newest_open(bool include_pin = true) {
        for (unsigned n = 0; n < count_; ++n) {
            unsigned pos = (start_ + count_ - 1u - n) % CAP;
            if (!ring_[pos].released && (include_pin || !pin_valid_ || ring_[pos].id != pinned_.id))
                return &ring_[pos];
        }
        if (include_pin && pin_valid_ && !pinned_.released) return &pinned_;
        return 0;
    }
    void mark(bool Provenance::*field) {
        pred_.*field = true;
        /* ee8e/FE01 are downstream of acquire in the real L2 transaction, so
         * update the live generation as chronology advances; snapshot-only
         * provenance would print a confident false zero for both. */
        Generation *g = newest_open();
        if (g) {
            g->post.*field = true;
            if (pin_valid_ && g->id == pinned_.id) pinned_.post.*field = true;
        }
    }
    void mark_rte() {
        pred_.rte = true;
        /* RTE closes the most recently released nested transaction.  Choosing
         * newest_open() here would falsely donate an inner RTE to its still-open
         * outer generation. */
        if (have_last_closed_) {
            Generation *g = last_closed_pin_ ? &pinned_ : &ring_[last_closed_pos_];
            g->post.rte = true;
            Generation *copy = ring_generation(g->id);
            if (copy) copy->post.rte = true;
        }
    }
    static void print_gen(FILE *f, const char *tag, const Generation *g) {
        if (!g) { fprintf(f, "[VMCS] %s NONE\n", tag); return; }
        fprintf(f, "[VMCS] %s gen=%llu source=%s released=%u release_serial=%llu a7=%08x/%08x depth=%d/%d/%d pred_vec=%d stub_r24=%08x pred_serial=%llu pre_l2=%u pre_exit=%u pre_ee8e=%u pre_fe01=%u pre_ee90=%u pre_rte=%u post_l2=%u post_exit=%u post_ee8e=%u post_fe01=%u post_ee90=%u post_rte=%u\n",
            tag, (unsigned long long)g->id,
            g->source == SOURCE_WORKER ? "worker" : (g->source == SOURCE_CALLBACK ? "callback" : "unknown"),
            g->released ? 1u : 0u,
            (unsigned long long)g->release_serial, g->acquire_a7, g->release_a7, g->depth_before,
            g->depth_after_acquire, g->depth_after_release, g->pred.vec,
            g->pred.stub_r24, (unsigned long long)g->pred.serial,
            g->pred.l2_entry, g->pred.exit_pass, g->pred.drain_call, g->pred.fe01,
            g->pred.drain_return, g->pred.rte, g->post.l2_entry, g->post.exit_pass,
            g->post.drain_call, g->post.fe01, g->post.drain_return, g->post.rte);
    }
    bool armed_, agree_, have_prev_, have_last_closed_, last_closed_pin_, pin_valid_;
    uint32_t base_, base_a_, base_b_, prev_;
    uint64_t derive_tries_, raw_, live_, common_, acquires_, releases_, next_id_;
    uint64_t overwritten_, underflow_, unretained_open_;
    int depth_;
    Provenance pred_;
    Generation pinned_;
    Generation ring_[CAP];
    unsigned start_, count_, last_closed_pos_;
};

} /* namespace ns_vm_cs_bracket */
#endif
