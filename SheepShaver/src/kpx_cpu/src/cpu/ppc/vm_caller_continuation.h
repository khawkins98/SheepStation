/* Bounded #1300 caller continuation. Observation only, shared by both engines.
 * Event 0 is a content/owner-authenticated survey call; retain 32 MORE arrivals.
 * Answer validity is explicit: a stored zero is not evidence of a return.
 * QEMU feeds sampled arrivals, so loss-free bookkeeping is not all-call coverage.
 */
#ifndef NS_VM_CALLER_CONTINUATION_H
#define NS_VM_CALLER_CONTINUATION_H
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define NS_CONT_WINDOWS 4
#define NS_CONT_EVENTS 33

enum NsContAnswer { NS_CONT_PENDING, NS_CONT_BRIDGE, NS_CONT_SAMPLE_EXACT,
    NS_CONT_SAMPLE_RELAXED, NS_CONT_UNREADABLE, NS_CONT_ABANDONED };
struct NsContEvent {
    uint64_t ordinal, witness, returned_witness;
    uint32_t sel, a0, caller, stub, answer, first_raw;
    uint32_t base, extent, prefix, raw_tag, raw_extent, words[4];
    unsigned a0_ok, caller_ok, bytes_ok, owner_ok, answer_state, raw_seen;
};
struct NsContWindow {
    struct NsContEvent event[NS_CONT_EVENTS];
    unsigned n, capped;
    uint64_t witness_start, witness_end, losses_start, losses_end;
};
struct NsContinuation {
    struct NsContWindow window[NS_CONT_WINDOWS];
    uint64_t witness, losses, arrivals, candidates, rejected, anchors, overflow;
    uint64_t first_dropped, last_dropped;
    unsigned n, raw_pending;
};
static inline void ns_cont_init(struct NsContinuation *c) { memset(c,0,sizeof(*c)); }
static inline int ns_cont_collecting(const struct NsContinuation *c) {
    unsigned w; for(w=0;w<c->n;++w) if(c->window[w].n<NS_CONT_EVENTS) return 1;
    return 0;
}
/* Figment grammar, matching src/include/c5_ptch_handle_extent.h:
 * NsC5PtchLogicalSize. QEMU's historical adapter exposes RAW block size;
 * owner bounds need logical payload size. Parity is tested against the actual
 * Sheep helper across all correction-byte values, not inferred from 7c20 alone.
 */
static inline int ns_cont_logical_extent(uint32_t tag,uint32_t raw,uint32_t *out) {
    uint32_t overhead=12u+(tag&255u);
    if(!out || (raw&15u) || raw<=overhead) return 0;
    *out=raw-overhead;return 1;
}
static inline int ns_cont_sheep_load(uint32_t logical,uint32_t prefix) {
    return logical==0x7c10u && prefix==0xd5e69250u;
}
/* Call only after the adapter's engine-specific current handle validation.
 * Prefix equality is bounded content evidence, not proof against heap reuse. */
static inline int ns_cont_owner(uint32_t base,uint32_t extent,uint32_t prefix,
                                uint32_t caller,unsigned caller_ok) {
    return prefix==0xd5e69250u && caller_ok && (uint64_t)caller>=(uint64_t)base+8u &&
        (uint64_t)caller+8u<=(uint64_t)base+extent;
}
static inline int ns_cont_anchor(const struct NsContEvent *e) {
    static const uint32_t pin[4]={0xfff4206c,0x00044e90,0x4a00584f,0x670a206e};
    /* Current allocation may have shrunk. Original resource identity is checked
     * by the adapter; current bounds and live bytes must still cover this site. */
    return e->caller_ok && e->bytes_ok && e->owner_ok &&
        e->prefix==0xd5e69250u && e->caller>=e->base &&
        e->caller-e->base==0x1196u && e->extent>=0x119eu &&
        !memcmp(e->words,pin,sizeof(pin));
}
static inline void ns_cont_arrival(struct NsContinuation *c,
                                  struct NsContEvent e, int candidate) {
    unsigned w;
    c->raw_pending=0;
    e.ordinal=++c->arrivals; e.witness=c->witness;
    e.answer_state=NS_CONT_PENDING; e.answer=0; e.raw_seen=0;
    e.returned_witness=0; e.first_raw=0;
    for(w=0;w<c->n;++w) {
        struct NsContWindow *v=&c->window[w];
        if(v->n && v->event[v->n-1].answer_state==NS_CONT_PENDING)
            v->event[v->n-1].answer_state=NS_CONT_ABANDONED;
        if(v->n<NS_CONT_EVENTS) {
            v->event[v->n++]=e;
            if(v->n==NS_CONT_EVENTS) v->capped=1;
        }
    }
    if(!candidate) return;
    ++c->candidates;
    if(!ns_cont_anchor(&e)) { ++c->rejected; return; }
    ++c->anchors;
    if(c->n==NS_CONT_WINDOWS) {
        if(!c->overflow) c->first_dropped=e.ordinal;
        c->last_dropped=e.ordinal; ++c->overflow; return;
    }
    { struct NsContWindow *v=&c->window[c->n++];
      v->event[0]=e;v->n=1;v->witness_start=c->witness;v->losses_start=c->losses; }
}
/* A foreign bridge arrival can otherwise donate its return to an older FE06
 * whose return was missed. Abandon without consuming a FE06 ordinal. */
static inline void ns_cont_foreign(struct NsContinuation *c) {
    unsigned w;c->raw_pending=0;
    for(w=0;w<c->n;++w) {
        struct NsContWindow *v=&c->window[w];
        if(v->event[v->n-1].answer_state==NS_CONT_PENDING)
            v->event[v->n-1].answer_state=NS_CONT_ABANDONED;
    }
}
static inline void ns_cont_return(struct NsContinuation *c, unsigned state, uint32_t answer) {
    unsigned w;
    for(w=0;w<c->n;++w) {
        struct NsContWindow *v=&c->window[w];
        struct NsContEvent *e=&v->event[v->n-1];
        if(e->ordinal==c->arrivals && e->answer_state==NS_CONT_PENDING) {
            e->answer_state=state;e->answer=answer;e->returned_witness=c->witness;
            if(state>=NS_CONT_BRIDGE && state<=NS_CONT_SAMPLE_RELAXED) c->raw_pending=1;
        }
    }
}
static inline void ns_cont_step(struct NsContinuation *c, uint32_t raw) {
    unsigned w; ++c->witness;
    if(!c->raw_pending) return;
    c->raw_pending=0;
    for(w=0;w<c->n;++w) {
        struct NsContWindow *v=&c->window[w];
        struct NsContEvent *e=&v->event[v->n-1];
        if(e->ordinal==c->arrivals && !e->raw_seen &&
           e->answer_state>=NS_CONT_BRIDGE && e->answer_state<=NS_CONT_SAMPLE_RELAXED) {
            e->first_raw=raw;e->raw_seen=1;
        }
    }
}
/* One CPU writer owns live state. Shutdown requests a copy at its safe point;
 * READY release/acquire publishes immutable bytes. A timeout must never read live
 * state: sigwait exit runs on another thread while the CPU may still execute. */
struct NsContSnapshot {
    unsigned state; /* 0 empty, 1 requested, 2 immutable ready */
    struct NsContinuation value;
    uint32_t handle, base, extent, prefix;
};
static inline void ns_cont_snapshot_request(struct NsContSnapshot *s) {
    unsigned empty=0;
    __atomic_compare_exchange_n(&s->state,&empty,1,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
}
static inline int ns_cont_snapshot_ready(const struct NsContSnapshot *s) {
    return __atomic_load_n(&s->state,__ATOMIC_ACQUIRE)==2;
}
/* Requester never accesses value until READY acquire. Timing is injected so
 * timeout/late publication exercise the same refusal path in offline controls. */
static inline int ns_cont_snapshot_wait(const struct NsContSnapshot *s,
    uint64_t (*now_ns)(void),void (*pause_once)(void),uint64_t budget_ns) {
    uint64_t start=now_ns();
    while(!ns_cont_snapshot_ready(s)) {
        if(now_ns()-start>=budget_ns) return 0;
        pause_once();
    }
    return 1;
}
static inline void ns_cont_snapshot_poll(struct NsContSnapshot *s,
    const struct NsContinuation *live,uint32_t handle,uint32_t base,uint32_t extent,uint32_t prefix) {
    if(__atomic_load_n(&s->state,__ATOMIC_ACQUIRE)!=1) return;
    s->value=*live;s->handle=handle;s->base=base;s->extent=extent;s->prefix=prefix;
    __atomic_store_n(&s->state,2,__ATOMIC_RELEASE);
}
/* One callback per COMPLETE line. The Sheep adapter locks stderr per callback;
 * long multi-fprintf rows previously interleaved with concurrent C5 output. */
static inline void ns_cont_report_at(const struct NsContinuation *c, void (*out)(const char *), const char *end) {
    char b[1024]; unsigned w,i;
    snprintf(b,sizeof(b),"[VM-CONT] SUMMARY witness=%llu losses=%llu observed_arrivals=%llu candidates=%llu rejected=%llu anchors=%llu stored=%u overflow=%llu dropped_first=%llu dropped_last=%llu end=%s\n",
      (unsigned long long)c->witness,(unsigned long long)c->losses,
      (unsigned long long)c->arrivals,(unsigned long long)c->candidates,
      (unsigned long long)c->rejected,(unsigned long long)c->anchors,c->n,
      (unsigned long long)c->overflow,(unsigned long long)c->first_dropped,(unsigned long long)c->last_dropped,end);out(b);
    for(w=0;w<c->n;++w) {
        const struct NsContWindow *v=&c->window[w];
        snprintf(b,sizeof(b),"[VM-CONT] WINDOW id=%u n=%u arrivals_end=%s witness_start=%llu witness_end=%llu losses_start=%llu losses_end=%llu answers_end=%s\n",w,v->n,v->capped?"CAP32":end,
          (unsigned long long)v->witness_start,(unsigned long long)c->witness,
          (unsigned long long)v->losses_start,(unsigned long long)c->losses,end);out(b);
        for(i=0;i<v->n;++i) {
            const struct NsContEvent *e=&v->event[i];
            snprintf(b,sizeof(b),"[VM-CONT] EVENT window=%u index=%u ordinal=%llu sel=%u a0=%08x a0_ok=%u caller=%08x caller_ok=%u stub=%08x answer_state=%u answer=%08x witness=%llu returned_witness=%llu raw_seen=%u first_raw=%08x owner_ok=%u base=%08x extent=%u extent_unit=logical raw_tag=%08x raw_extent=%u prefix=%08x bytes_ok=%u words=%08x,%08x,%08x,%08x\n",
              w,i,(unsigned long long)e->ordinal,e->sel,e->a0,e->a0_ok,e->caller,e->caller_ok,e->stub,e->answer_state,e->answer,
              (unsigned long long)e->witness,(unsigned long long)e->returned_witness,e->raw_seen,e->first_raw,e->owner_ok,e->base,e->extent,e->raw_tag,e->raw_extent,e->prefix,e->bytes_ok,e->words[0],e->words[1],e->words[2],e->words[3]);out(b);
        }
    }
}
static inline void ns_cont_report(struct NsContinuation *c, void (*out)(const char *)) {
    ns_cont_report_at(c,out,"PROCESS_END");
}
#endif
