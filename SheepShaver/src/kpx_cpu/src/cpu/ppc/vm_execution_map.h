#ifndef NS_VM_EXECUTION_MAP_H
#define NS_VM_EXECUTION_MAP_H
/* Bounded observation accumulator, not an instruction trace or owner classifier.
 * One serialized producer owns ALL calls (including witness); stop that producer
 * before finish/report. A shutdown thread must request an owner-produced
 * immutable snapshot and observe its release/acquire ACK; copying/formatting
 * live state from atexit is a data race, even if output lines use a mutex.
 * No atomics or cross-thread shutdown safety are provided here.
 * Bindings acquire monotonic timestamps and authenticate the starting return.
 * A callback witness has no timestamp: pending deltas belong to an interval
 * ending at sample(), NOT necessarily to that sample's bin. This distinction
 * prevents amortized clocks from manufacturing per-bin execution counts.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#define NS_EXEC_BINS 256u
#define NS_EXEC_BIN_NS UINT64_C(2000000000)
#define NS_EXEC_LANES 2u
#define NS_EXEC_FREQ 16u
#define NS_EXEC_FIRST 4u
#define NS_EXEC_TAIL 8u
#define NS_EXEC_MARKERS 16u
#define NS_EXEC_OUTPUT_MAX (2u*1024u*1024u)
enum NsExecLane { NS_EXEC_PPC_CALLBACK, NS_EXEC_DR68K_RAW };
/* words are exactly the binding's declared 16-byte window, never a code-object
 * identity. Readable zero bytes, failed reads and unattempted/unknown bytes are distinct keys. */
struct NsExecKey { uint32_t pc, words[4]; uint8_t pc_ok, bytes_ok, pc_read_failed, bytes_read_failed; };
struct NsExecSample { struct NsExecKey key; uint32_t offset_ms; };
struct NsExecFrequency { struct NsExecKey key; uint64_t count; };
struct NsExecBinLane {
    uint64_t samples, witness_delta, pc_unreadable, bytes_unreadable, overflow;
    /* Callbacks pending since the last retained sample, NOT since a clock check.
     * A binding may check time every 4096 callbacks but retain only every 100 ms;
     * a larger value therefore does not demonstrate a broken clock cadence. */
    uint64_t max_unchecked_callbacks,span_begin_ns,span_end_ns,cross_bin_spans;
    uint64_t pc_unknown,bytes_unknown,first_ns,last_ns,transitions;
    uint32_t nfreq,nfirst,ntail,tail_next;
    struct NsExecFrequency freq[NS_EXEC_FREQ];
    struct NsExecSample first[NS_EXEC_FIRST],tail[NS_EXEC_TAIL];
};
struct NsExecMarker { uint64_t elapsed_ns,id,witness[NS_EXEC_LANES]; };
struct NsExecutionMap {
    unsigned enabled,started,finished,overrun,clock_errors,invalid_lane;
    uint64_t origin_ns,last_ns,end_ns,postfinish_writes;
    uint64_t witness[NS_EXEC_LANES],pending[NS_EXEC_LANES];
    uint64_t max_unchecked[NS_EXEC_LANES],last_sample_ns[NS_EXEC_LANES];
    uint64_t max_sample_gap_ns[NS_EXEC_LANES],unwitnessed[NS_EXEC_LANES];
    unsigned have_sample[NS_EXEC_LANES],marker_n,observed_bins;
    uint64_t marker_overflow;
    struct NsExecMarker marker[NS_EXEC_MARKERS];
    struct NsExecBinLane bin[NS_EXEC_BINS][NS_EXEC_LANES];
};
static inline void ns_exec_init(struct NsExecutionMap *m,unsigned enabled) {
    memset(m,0,sizeof(*m));m->enabled=!!enabled;
}
static inline int ns_exec_start(struct NsExecutionMap *m,uint64_t now_ns,unsigned validated_return) {
    if(m->finished){++m->postfinish_writes;return 0;}
    if(!m->enabled || m->started || !validated_return)return 0;
    m->started=1;m->origin_ns=m->last_ns=now_ns;return 1;
}
static inline int ns_exec_active(struct NsExecutionMap *m) {
    if(m->finished){++m->postfinish_writes;return 0;}
    return m->enabled && m->started;
}
static inline int ns_exec_lane(struct NsExecutionMap *m,unsigned lane) {
    if(lane<NS_EXEC_LANES)return 1;
    ++m->invalid_lane;return 0;
}
static inline void ns_exec_witness(struct NsExecutionMap *m,unsigned lane) {
    if(!ns_exec_active(m) || !ns_exec_lane(m,lane))return;
    ++m->witness[lane];++m->pending[lane];
    if(m->pending[lane]>m->max_unchecked[lane])m->max_unchecked[lane]=m->pending[lane];
}
static inline int ns_exec_time(struct NsExecutionMap *m,uint64_t now_ns) {
    if(now_ns<m->last_ns){++m->clock_errors;return 0;}
    m->last_ns=now_ns;
    if(now_ns-m->origin_ns>NS_EXEC_BINS*NS_EXEC_BIN_NS)m->overrun=1;
    return 1;
}
static inline void ns_exec_mark(struct NsExecutionMap *m,uint64_t now_ns,uint64_t id) {
    if(!ns_exec_active(m) || !ns_exec_time(m,now_ns))return;
    if(m->marker_n==NS_EXEC_MARKERS){++m->marker_overflow;return;}
    m->marker[m->marker_n].elapsed_ns=now_ns-m->origin_ns;
    m->marker[m->marker_n].id=id;
    for(unsigned lane=0;lane<NS_EXEC_LANES;++lane)m->marker[m->marker_n].witness[lane]=m->witness[lane];
    ++m->marker_n;
}
static inline int ns_exec_key_equal(const struct NsExecKey *a,const struct NsExecKey *b) {
    return a->pc==b->pc && a->pc_ok==b->pc_ok && a->bytes_ok==b->bytes_ok &&
        a->pc_read_failed==b->pc_read_failed && a->bytes_read_failed==b->bytes_read_failed &&
        memcmp(a->words,b->words,sizeof(a->words))==0;
}
static inline void ns_exec_sample(struct NsExecutionMap *m,uint64_t now_ns,unsigned lane,
                                  struct NsExecKey key) {
    uint64_t elapsed,gap,span_begin;unsigned i;struct NsExecBinLane *b;struct NsExecSample s;
    if(!ns_exec_active(m) || !ns_exec_lane(m,lane) || !ns_exec_time(m,now_ns))return;
    elapsed=now_ns-m->origin_ns;
    if(elapsed>=NS_EXEC_BINS*NS_EXEC_BIN_NS){m->overrun=1;return;}
    b=&m->bin[elapsed/NS_EXEC_BIN_NS][lane];
    span_begin=(m->have_sample[lane]?m->last_sample_ns[lane]:m->origin_ns)-m->origin_ns;
    if(!b->samples)b->span_begin_ns=span_begin;
    b->span_end_ns=elapsed;
    if(span_begin/NS_EXEC_BIN_NS!=elapsed/NS_EXEC_BIN_NS)++b->cross_bin_spans;
    if(m->observed_bins<elapsed/NS_EXEC_BIN_NS+1)m->observed_bins=(unsigned)(elapsed/NS_EXEC_BIN_NS+1);
    gap=elapsed-span_begin;
    if(gap>m->max_sample_gap_ns[lane])m->max_sample_gap_ns[lane]=gap;
    m->last_sample_ns[lane]=now_ns;m->have_sample[lane]=1;
    if(!m->pending[lane])++m->unwitnessed[lane];
    b->witness_delta+=m->pending[lane];
    if(m->pending[lane]>b->max_unchecked_callbacks)b->max_unchecked_callbacks=m->pending[lane];
    m->pending[lane]=0;
    key.pc_ok=!!key.pc_ok;key.bytes_ok=!!key.bytes_ok;
    key.pc_read_failed=!key.pc_ok && !!key.pc_read_failed;
    key.bytes_read_failed=!key.bytes_ok && !!key.bytes_read_failed;
    if(!key.pc_ok){key.pc=0;if(key.pc_read_failed)++b->pc_unreadable;else ++b->pc_unknown;}
    if(!key.bytes_ok){memset(key.words,0,sizeof(key.words));
        if(key.bytes_read_failed)++b->bytes_unreadable;else ++b->bytes_unknown;}
    s.key=key;s.offset_ms=(uint32_t)(elapsed/UINT64_C(1000000));
    if(!b->samples)b->first_ns=elapsed;
    b->last_ns=elapsed;++b->samples;
    /* Preserve transitions through long repeated samples; counts above still
     * witness every observation. Content/validity changes at one PC count too. */
    if(!b->ntail || !ns_exec_key_equal(&key,&b->tail[(b->tail_next+NS_EXEC_TAIL-1)%NS_EXEC_TAIL].key)) {
        ++b->transitions;
        if(b->nfirst<NS_EXEC_FIRST)b->first[b->nfirst++]=s;
        b->tail[b->tail_next]=s;b->tail_next=(b->tail_next+1)%NS_EXEC_TAIL;
        if(b->ntail<NS_EXEC_TAIL)++b->ntail;
    }
    for(i=0;i<b->nfreq;++i)if(ns_exec_key_equal(&key,&b->freq[i].key)){
        ++b->freq[i].count;return;
    }
    if(b->nfreq<NS_EXEC_FREQ){b->freq[b->nfreq].key=key;b->freq[b->nfreq++].count=1;}
    else ++b->overflow; /* Unrepresented samples, not an estimated unique-PC count. */
}
static inline void ns_exec_finish(struct NsExecutionMap *m,uint64_t now_ns) {
    unsigned lane;
    if(!ns_exec_active(m))return;
    if(!ns_exec_time(m,now_ns))return;
    m->finished=1;m->end_ns=now_ns;
    for(lane=0;lane<NS_EXEC_LANES;++lane){
        uint64_t gap=now_ns-(m->have_sample[lane]?m->last_sample_ns[lane]:m->origin_ns);
        if(gap>m->max_sample_gap_ns[lane])m->max_sample_gap_ns[lane]=gap;
    }
    /* Pending witnesses stay UNPLACED; shutdown must not invent their PCs/time. */
}
/* Structural finalization only: missing lanes remain UNOBSERVED below. */
static inline int ns_exec_receipt_complete(const struct NsExecutionMap *m) {
    return m->started && m->finished && !m->overrun && !m->clock_errors &&
        !m->invalid_lane && !m->postfinish_writes;
}
/* Sink returns success only after accepting the whole line. A missing trailer
 * or a false return makes the output incomplete; report never finalizes capture.
 * Consumers must inspect lane/bin unknowns and losses even for complete receipts.
 */
typedef int (*NsExecWrite)(void *,const char *,size_t);
struct NsExecOutput { NsExecWrite write;void *opaque;size_t bytes;int ok; };
static inline void ns_exec_line(struct NsExecOutput *o,const char *fmt,...) {
    char buf[768];int n;va_list ap;
    if(!o->ok)return;
    va_start(ap,fmt);n=vsnprintf(buf,sizeof(buf),fmt,ap);va_end(ap);
    if(n<0 || (size_t)n>=sizeof(buf) || o->bytes+(size_t)n>NS_EXEC_OUTPUT_MAX){o->ok=0;return;}
    if(!o->write(o->opaque,buf,(size_t)n)){o->ok=0;return;}
    o->bytes+=(size_t)n;
}
static inline void ns_exec_key_line(struct NsExecOutput *o,unsigned bin,unsigned lane,
                                    const char *kind,unsigned index,const struct NsExecKey *k,
                                    uint64_t value) {
    ns_exec_line(o,"[EXEC-MAP] KEY b=%u l=%u k=%s i=%u v=%llu p=%u pc=%08x r=%u pf=%u rf=%u w=%08x,%08x,%08x,%08x\n",
        bin,lane,kind,index,(unsigned long long)value,k->pc_ok,k->pc,k->bytes_ok,k->pc_read_failed,k->bytes_read_failed,
        k->words[0],k->words[1],k->words[2],k->words[3]);
}
static inline int ns_exec_report(const struct NsExecutionMap *m,NsExecWrite write,void *opaque,size_t *bytes) {
    struct NsExecOutput o;uint64_t duration;unsigned bins,i,lane,j;
    o.write=write;o.opaque=opaque;o.bytes=0;o.ok=write!=NULL;
    duration=m->started?(m->finished?m->end_ns:m->last_ns)-m->origin_ns:0;
    bins=duration>=NS_EXEC_BINS*NS_EXEC_BIN_NS?NS_EXEC_BINS:
        (m->started?(unsigned)((duration/NS_EXEC_BIN_NS)+!!(duration%NS_EXEC_BIN_NS)):0);
    if(bins<m->observed_bins)bins=m->observed_bins;
    if(m->started && !bins)bins=1;
    ns_exec_line(&o,"[EXEC-MAP] BEGIN enabled=%u started=%u finished=%u duration_ns=%llu bins=%u units=0:ppc-callback,1:dr68k-raw-sample witness_attribution=interval-ending-bin ownership=UNKNOWN key_v=freq:count,first/tail:transition_elapsed_ms key_p=pc_ok key_r=bytes_ok key_pf/rf=read_failed whole_execution_claim=0\n",
        m->enabled,m->started,m->finished,(unsigned long long)duration,bins);
    for(lane=0;lane<NS_EXEC_LANES;++lane) {
        unsigned sampled_bins=0;
        for(i=0;i<bins;++i)if(m->bin[i][lane].samples)++sampled_bins;
        ns_exec_line(&o,"[EXEC-MAP] LANE lane=%u witnesses=%llu unplaced_tail=%llu max_unchecked_callbacks=%llu max_sample_gap_ns=%llu unwitnessed_samples=%llu tail_begin_ns=%llu tail_end_ns=%llu sampled_bins=%u elapsed_bins=%u sampling_coverage=%s\n",
            lane,(unsigned long long)m->witness[lane],(unsigned long long)m->pending[lane],
            (unsigned long long)m->max_unchecked[lane],(unsigned long long)m->max_sample_gap_ns[lane],
            (unsigned long long)m->unwitnessed[lane],
            (unsigned long long)(m->have_sample[lane]?m->last_sample_ns[lane]-m->origin_ns:0),
            (unsigned long long)duration,sampled_bins,bins,
            !sampled_bins?"UNOBSERVED":sampled_bins<bins?"PARTIAL":"ALL_BINS_HAVE_SAMPLES");
    }
    for(i=0;i<m->marker_n;++i)ns_exec_line(&o,"[EXEC-MAP] MARK elapsed_ns=%llu id=%llu witness0=%llu witness1=%llu\n",
        (unsigned long long)m->marker[i].elapsed_ns,(unsigned long long)m->marker[i].id,
        (unsigned long long)m->marker[i].witness[0],(unsigned long long)m->marker[i].witness[1]);
    for(i=0;i<bins;++i)for(lane=0;lane<NS_EXEC_LANES;++lane){
        const struct NsExecBinLane *b=&m->bin[i][lane];
        ns_exec_line(&o,"[EXEC-MAP] BIN bin=%u lane=%u state=%s partial=%u samples=%llu witness_delta=%llu first_ns=%llu last_ns=%llu pc_unreadable=%llu bytes_unreadable=%llu pc_unknown=%llu bytes_unknown=%llu overflow_samples=%llu max_unchecked_callbacks=%llu span_begin_ns=%llu span_end_ns=%llu cross_bin_spans=%llu transitions=%llu\n",
            i,lane,b->samples?"SAMPLED":"UNOBSERVED",(unsigned)(i+1==bins && ((uint64_t)i*NS_EXEC_BIN_NS>=duration || duration%NS_EXEC_BIN_NS!=0)),
            (unsigned long long)b->samples,(unsigned long long)b->witness_delta,(unsigned long long)b->first_ns,(unsigned long long)b->last_ns,
            (unsigned long long)b->pc_unreadable,(unsigned long long)b->bytes_unreadable,
            (unsigned long long)b->pc_unknown,(unsigned long long)b->bytes_unknown,
            (unsigned long long)b->overflow,(unsigned long long)b->max_unchecked_callbacks,
            (unsigned long long)b->span_begin_ns,(unsigned long long)b->span_end_ns,
            (unsigned long long)b->cross_bin_spans,(unsigned long long)b->transitions);
        for(j=0;j<b->nfreq;++j)ns_exec_key_line(&o,i,lane,"freq",j,&b->freq[j].key,b->freq[j].count);
        for(j=0;j<b->nfirst;++j)ns_exec_key_line(&o,i,lane,"first",j,&b->first[j].key,b->first[j].offset_ms);
        for(j=0;j<b->ntail;++j){unsigned k=(b->tail_next+NS_EXEC_TAIL-b->ntail+j)%NS_EXEC_TAIL;
            ns_exec_key_line(&o,i,lane,"tail",j,&b->tail[k].key,b->tail[k].offset_ms);}
    }
    ns_exec_line(&o,"[EXEC-MAP] END structural_complete=%u overrun=%u clock_errors=%u invalid_lane=%u postfinish_writes=%llu marker_overflow=%llu\n",
        ns_exec_receipt_complete(m),m->overrun,m->clock_errors,m->invalid_lane,
        (unsigned long long)m->postfinish_writes,(unsigned long long)m->marker_overflow);
    if(bytes)*bytes=o.bytes;
    return o.ok;
}
#endif
