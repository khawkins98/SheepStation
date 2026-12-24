#ifndef NEWSHEEP_QEMU_FINAL_SELECTION_STATE_H
#define NEWSHEEP_QEMU_FINAL_SELECTION_STATE_H

#include <stdint.h>

#define NS_QFS_CAP 1u

enum NsQfsStatus { NS_QFS_NOT_REACHED, NS_QFS_PENDING, NS_QFS_REJECT,
                    NS_QFS_UNAVAILABLE, NS_QFS_PASS };
enum NsQfsPath { NS_QFS_PATH_NONE, NS_QFS_PATH_FAST, NS_QFS_PATH_FULL };
enum NsQfsPhase { NS_QFS_WAIT_OWNER, NS_QFS_DISCOVER, NS_QFS_WAIT_DECISION,
                  NS_QFS_WAIT_PATH, NS_QFS_WAIT_CB, NS_QFS_WAIT_SRR0,
                  NS_QFS_WAIT_SRR1, NS_QFS_WAIT_RFI, NS_QFS_WAIT_RESUME,
                  NS_QFS_COMPLETE };

struct NsQfsRow {
    uint32_t generation, r30, r31, selected_tcb, selected_cb;
    uint32_t raw_srr0, raw_srr1, spr_srr0, spr_srr1;
    uint32_t resume_hash;
    enum NsQfsPath path;
    unsigned complete;
};

struct NsQemuFinalSelection {
    enum NsQfsStatus status;
    enum NsQfsPhase phase;
    uint32_t generation, scheduler, scheduler_hash;
    uint32_t decision, fast_target, full_target, cb_load, cb_after;
    uint32_t mtsrr0, mtsrr1, rfi, cb_offset;
    unsigned discoveries, rows, overflow;
    const char *reason;
    struct NsQfsRow row[NS_QFS_CAP];
};

static inline void ns_qfs_owner(struct NsQemuFinalSelection *s, uint32_t generation)
{
    if (!generation || s->status == NS_QFS_REJECT ||
        s->status == NS_QFS_UNAVAILABLE || s->generation) return;
    s->generation = generation;
    s->status = NS_QFS_PENDING;
    s->phase = NS_QFS_DISCOVER;
}

static inline int ns_qfs_freeze(struct NsQemuFinalSelection *s,
                                enum NsQfsStatus status, const char *reason)
{
    if (s->status == NS_QFS_REJECT || s->status == NS_QFS_UNAVAILABLE) return 0;
    s->status = status; s->reason = reason; return 0;
}

static inline int ns_qfs_discovered(struct NsQemuFinalSelection *s,
    uint32_t scheduler, uint32_t hash, uint32_t decision,
    uint32_t fast_target, uint32_t full_target, uint32_t cb_load,
    uint32_t cb_after, uint32_t cb_offset, uint32_t mtsrr0,
    uint32_t mtsrr1, uint32_t rfi)
{
    if (s->phase != NS_QFS_DISCOVER || !s->generation)
        return ns_qfs_freeze(s, NS_QFS_REJECT, "discovery-order");
    ++s->discoveries;
    if (s->discoveries > 1)
        return ns_qfs_freeze(s, NS_QFS_REJECT, "ambiguous-signature");
    s->scheduler = scheduler; s->scheduler_hash = hash;
    s->decision = decision; s->fast_target = fast_target;
    s->full_target = full_target; s->cb_load = cb_load;
    s->cb_after = cb_after; s->cb_offset = cb_offset;
    s->mtsrr0 = mtsrr0; s->mtsrr1 = mtsrr1; s->rfi = rfi;
    s->phase = NS_QFS_WAIT_DECISION;
    return 1;
}

static inline int ns_qfs_decision(struct NsQemuFinalSelection *s,
                                  uint32_t r30, uint32_t r31)
{
    if (s->phase != NS_QFS_WAIT_DECISION) return 0;
    if (s->rows >= NS_QFS_CAP) {
        ++s->overflow;
        return ns_qfs_freeze(s, NS_QFS_REJECT, "cap-exceeded");
    }
    struct NsQfsRow *r = &s->row[s->rows];
    r->generation = s->generation; r->r30 = r30; r->r31 = r31;
    s->status = NS_QFS_PENDING; s->phase = NS_QFS_WAIT_PATH; return 1;
}

static inline int ns_qfs_path(struct NsQemuFinalSelection *s, uint32_t pc)
{
    if (s->phase != NS_QFS_WAIT_PATH) return 0;
    struct NsQfsRow *r = &s->row[s->rows];
    if (pc == s->fast_target) {
        r->path = NS_QFS_PATH_FAST; r->selected_tcb = r->r31;
        if (r->r30 != r->r31)
            return ns_qfs_freeze(s, NS_QFS_REJECT, "fast-selection-relation");
        s->phase = NS_QFS_WAIT_SRR0; return 1;
    }
    if (pc == s->full_target) {
        r->path = NS_QFS_PATH_FULL; r->selected_tcb = r->r30;
        s->phase = NS_QFS_WAIT_CB; return 1;
    }
    return 0;
}

static inline int ns_qfs_cb(struct NsQemuFinalSelection *s,
                            uint32_t selected_cb, uint32_t memory_cb)
{
    if (s->phase != NS_QFS_WAIT_CB) return 0;
    if (selected_cb != memory_cb)
        return ns_qfs_freeze(s, NS_QFS_REJECT, "tcb-cb-relation");
    s->row[s->rows].selected_cb = selected_cb;
    s->phase = NS_QFS_WAIT_SRR0; return 1;
}

static inline int ns_qfs_raw_srr0(struct NsQemuFinalSelection *s, uint32_t v)
{
    if (s->phase != NS_QFS_WAIT_SRR0) return 0;
    s->row[s->rows].raw_srr0 = v; s->phase = NS_QFS_WAIT_SRR1; return 1;
}
static inline int ns_qfs_raw_srr1(struct NsQemuFinalSelection *s, uint32_t v)
{
    if (s->phase != NS_QFS_WAIT_SRR1) return 0;
    s->row[s->rows].raw_srr1 = v; s->phase = NS_QFS_WAIT_RFI; return 1;
}
static inline int ns_qfs_rfi(struct NsQemuFinalSelection *s,
                             uint32_t srr0, uint32_t srr1)
{
    if (s->phase != NS_QFS_WAIT_RFI) return 0;
    struct NsQfsRow *r = &s->row[s->rows];
    r->spr_srr0 = srr0; r->spr_srr1 = srr1;
    if (r->raw_srr0 != srr0 || r->raw_srr1 != srr1)
        return ns_qfs_freeze(s, NS_QFS_REJECT, "raw-spr-relation");
    s->phase = NS_QFS_WAIT_RESUME; return 1;
}
static inline int ns_qfs_resume(struct NsQemuFinalSelection *s,
                                uint32_t pc, uint32_t hash)
{
    if (s->phase != NS_QFS_WAIT_RESUME) return 0;
    struct NsQfsRow *r = &s->row[s->rows];
    if (pc != r->raw_srr0)
        return ns_qfs_freeze(s, NS_QFS_REJECT, "rfi-successor");
    r->resume_hash = hash; r->complete = 1; ++s->rows;
    s->status = NS_QFS_PASS; s->phase = NS_QFS_COMPLETE; return 1;
}

#endif
