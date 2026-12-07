#include "ofci_claim_epoch_observer.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <time.h>
#include "ns_exit_dumps.h"
static uint64_t sequence;
static uint32_t next_claim_id;
static OfciClaimEpochObserver singleton;
static bool report_registered;
uint64_t ofci_claim_epoch_next_sequence(){return __atomic_add_fetch(&sequence,1u,__ATOMIC_RELAXED);}
void ofci_claim_epoch_init(OfciClaimEpochObserver *o,OfciClaimReadByte r,void *p){if(o){std::memset(o,0,sizeof(*o));o->reader=r;o->opaque=p;}}
static uint64_t now_ns(){timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return(uint64_t)t.tv_sec*1000000000u+t.tv_nsec;}
/* Shared hash primitive: identical read/FNV-1a/timing behavior as the original
 * inline snap() body, factored out so Phase 1's intermediate rounds (below)
 * hash into an arbitrary OfciClaimEpochHash slot instead of only epoch[e]. No
 * change to what is computed or how -- purely a signature generalization. */
static void hash_span(OfciClaimEpochObserver *o,const OfciClaimObservedSpan &s,OfciClaimEpochHash &h){uint64_t begin=now_ns();h.sequence=ofci_claim_epoch_next_sequence();h.fnv1a=14695981039346656037ull;h.valid=o->reader!=0;for(uint64_t p=s.lo;h.valid&&p<s.hi;p++){uint8_t v;if(!o->reader(o->opaque,(uint32_t)p,&v)){h.valid=false;h.read_failures++;break;}h.fnv1a=(h.fnv1a^v)*1099511628211ull;h.bytes_read++;}h.duration_ns=now_ns()-begin;}
static void snap(OfciClaimEpochObserver *o,OfciClaimObservedSpan&s,OfciClaimEpoch e){hash_span(o,s,s.epoch[e]);}
/* #1166 Phase 1: re-hash EVERY span currently on record into this claim-admission
 * round's intermediate slot. Called once per successful new-claim admission
 * (see ofci_claim_epoch_add_claim), after the new span(s) are already appended,
 * so it also covers the just-admitted span(s) at their own birth ordinal.
 * Bounded by OFCI_CLAIM_MAX_INTERMEDIATE; a round past the cap is skipped and
 * counted (visible gap), never silently dropped. Purely additive: does not
 * touch epoch[], scheduled_bytes, or any admission/rejection accounting. */
static void snapshot_intermediate_all(OfciClaimEpochObserver*o){uint32_t ord=o->admission_count;if(ord<OFCI_CLAIM_MAX_INTERMEDIATE){for(uint32_t i=0;i<o->span_count;i++)hash_span(o,o->spans[i],o->spans[i].intermediate[ord]);}else{o->rejected_intermediate_overflow++;}o->admission_count++;}
struct Hull{uint64_t lo,hi;};
static void append_span(OfciClaimEpochObserver*o,uint32_t id,const Hull&h,OfciClaimSpanKind kind){OfciClaimObservedSpan&s=o->spans[o->span_count++];s.id=id;s.lo=(uint32_t)h.lo;s.hi=h.hi;s.kind=kind;s.birth_ordinal=o->admission_count;snap(o,s,OFCI_CLAIM_BIRTH);}
/* Validate every hull, required slot, and cumulative scheduled hash work before mutating
 * the observer. A rejected claim therefore cannot leave a partial hash. */
static bool admit(OfciClaimEpochObserver*o,uint32_t id,const Hull*h,const OfciClaimSpanKind*kind,uint32_t count){if(!o||!count)return false;uint64_t work=o->scheduled_bytes;for(uint32_t i=0;i<count;i++){if(h[i].lo>=h[i].hi||h[i].hi>=0x100000000ull){o->rejected_wrap++;std::fprintf(stderr,"[OFCI-CLAIM-EPOCH] REJECT claim id=%u reason=unrepresentable lo=%08llx hi=%09llx\n",id,(unsigned long long)h[i].lo,(unsigned long long)h[i].hi);return false;}if(kind[i]!=OFCI_CLAIM_DIRECT_OCCUPIED&&kind[i]!=OFCI_CLAIM_DIRECT_RESERVED)return false;work+=h[i].hi-h[i].lo;}if(count>OFCI_CLAIM_MAX_SPANS-o->span_count){o->rejected_overflow++;std::fprintf(stderr,"[OFCI-CLAIM-EPOCH] REJECT claim id=%u reason=capacity need=%u have=%u\n",id,count,OFCI_CLAIM_MAX_SPANS-o->span_count);return false;}if(work>OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES){o->rejected_budget++;std::fprintf(stderr,"[OFCI-CLAIM-EPOCH] REJECT claim id=%u reason=work-budget bytes=%llu max=%u\n",id,(unsigned long long)work,OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES);return false;}for(uint32_t i=0;i<count;i++)append_span(o,id,h[i],kind[i]);o->scheduled_bytes=work;return true;}
bool ofci_claim_epoch_add_direct(OfciClaimEpochObserver*o,uint32_t id,uint32_t base,uint32_t size,OfciClaimSpanKind kind){if(!o||!size)return false;Hull h={base,(uint64_t)base+size};return admit(o,id,&h,&kind,1);}
bool ofci_claim_epoch_add_direct_claim(OfciClaimEpochObserver*o,uint32_t id,uint32_t base,uint32_t size){if(!o||!size)return false;uint64_t end=(uint64_t)base+size;Hull h[2]={{base,end},{(uint64_t)base&~0xfffull,(end+0xfffull)&~0xfffull}};OfciClaimSpanKind kind[2]={OFCI_CLAIM_DIRECT_OCCUPIED,OFCI_CLAIM_DIRECT_RESERVED};uint32_t count=h[0].lo==h[1].lo&&h[0].hi==h[1].hi?1:2;return admit(o,id,h,kind,count);}
void ofci_claim_epoch_note_mmu_metadata(OfciClaimEpochObserver*o){if(o)o->mmu_metadata_count++;}
void ofci_claim_epoch_snapshot(OfciClaimEpochObserver*o,OfciClaimEpoch e){if(!o||e<=OFCI_CLAIM_BIRTH||e>=OFCI_CLAIM_EPOCH_COUNT)return;for(uint32_t i=0;i<o->span_count;i++)snap(o,o->spans[i],e);}
bool ofci_claim_epoch_enabled(){static int on=-1;if(on<0){const char*e=getenv("NS_M18_OFCI_CLAIM_INTEGRITY");on=e&&*e&&strcmp(e,"0");}return on==1;}
static void report(){if(!ofci_claim_epoch_enabled())return;ofci_claim_epoch_take(OFCI_CLAIM_EXIT);if(!singleton.ata856.seen)std::fprintf(stderr,"[OFCI-CLAIM-EPOCH] INVALID ATA856 missing\n");std::fprintf(stderr,"[OFCI-CLAIM-EPOCH] FINAL spans=%u span_cap=%u scheduled_bytes=%llu scheduled_cap=%u overflow=%u wrap=%u budget=%u mmu=NOT_MEASURED nk=NOT_MEASURED ata_seen=%llu ata_valid=%u ordinal=%llu cmd=%02x sc=%02x lba=%06x status=%02x error=%02x\n",singleton.span_count,OFCI_CLAIM_MAX_SPANS,(unsigned long long)singleton.scheduled_bytes,OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES,singleton.rejected_overflow,singleton.rejected_wrap,singleton.rejected_budget,(unsigned long long)singleton.ata856.seen,singleton.ata856.valid?1u:0u,(unsigned long long)singleton.ata856.ordinal,singleton.ata856.command,singleton.ata856.seccount,singleton.ata856.lba,singleton.ata856.status,singleton.ata856.error);for(uint32_t i=0;i<singleton.span_count;i++)for(unsigned e=0;e<OFCI_CLAIM_EPOCH_COUNT;e++){const OfciClaimObservedSpan&s=singleton.spans[i];const OfciClaimEpochHash&h=s.epoch[e];std::fprintf(stderr,"[OFCI-CLAIM-EPOCH] id=%u kind=%u span=%08x:%08llx epoch=%u seq=%llu hash=%016llx valid=%u bytes=%u failures=%u duration_ns=%llu\n",s.id,s.kind,s.lo,(unsigned long long)s.hi,e,(unsigned long long)h.sequence,(unsigned long long)h.fnv1a,h.valid,h.bytes_read,h.read_failures,(unsigned long long)h.duration_ns);}
    /* #1166 Phase 1 (additive only -- the four lines/loop above are unchanged):
     * one row per (span, claim-admission-round) from the span's own birth
     * ordinal through the last round taken, letting an offline pass reconstruct
     * an exact per-span change/self-revert count instead of only the
     * birth/856 two-point diff above. */
    uint32_t rounds=singleton.admission_count<OFCI_CLAIM_MAX_INTERMEDIATE?singleton.admission_count:OFCI_CLAIM_MAX_INTERMEDIATE;
    std::fprintf(stderr,"[OFCI-CLAIM-INTERMEDIATE] FINAL admissions=%u cap=%u overflow=%u\n",singleton.admission_count,OFCI_CLAIM_MAX_INTERMEDIATE,singleton.rejected_intermediate_overflow);
    for(uint32_t i=0;i<singleton.span_count;i++){const OfciClaimObservedSpan&s=singleton.spans[i];for(uint32_t ord=s.birth_ordinal;ord<rounds;ord++){const OfciClaimEpochHash&h=s.intermediate[ord];std::fprintf(stderr,"[OFCI-CLAIM-INTERMEDIATE] id=%u span=%08x:%08llx ordinal=%u seq=%llu hash=%016llx valid=%u bytes=%u failures=%u duration_ns=%llu\n",s.id,s.lo,(unsigned long long)s.hi,ord,(unsigned long long)h.sequence,(unsigned long long)h.fnv1a,h.valid,h.bytes_read,h.read_failures,(unsigned long long)h.duration_ns);}}}
void ofci_claim_epoch_configure(OfciClaimReadByte r,void*p){if(!ofci_claim_epoch_enabled())return;ofci_claim_epoch_init(&singleton,r,p);if(!report_registered){NS_EXIT_DUMP(report);report_registered=true;}}
void ofci_claim_epoch_reset_producers(){next_claim_id=0;}
uint32_t ofci_claim_epoch_next_claim_id(){return++next_claim_id;}
void ofci_claim_epoch_reset(){if(ofci_claim_epoch_enabled()){OfciClaimReadByte r=singleton.reader;void*p=singleton.opaque;ofci_claim_epoch_init(&singleton,r,p);ofci_claim_epoch_reset_producers();}}
bool ofci_claim_epoch_add_claim(uint32_t id,uint32_t base,uint32_t size){if(!ofci_claim_epoch_enabled())return false;bool ok=ofci_claim_epoch_add_direct_claim(&singleton,id,base,size);
    /* #1166 Phase 1: event-driven only -- one intermediate round per successful
     * guest-`claim` admission, no periodic timer and no new per-call stderr I/O
     * (output stays deferred to report(), below). A rejected claim (ok==false)
     * is not an admission event and does not advance admission_count. */
    if(ok)snapshot_intermediate_all(&singleton);return ok;}
void ofci_claim_epoch_note_mmu(){if(ofci_claim_epoch_enabled())ofci_claim_epoch_note_mmu_metadata(&singleton);}
void ofci_claim_epoch_take(OfciClaimEpoch e){if(ofci_claim_epoch_enabled())ofci_claim_epoch_snapshot(&singleton,e);}
void ofci_claim_epoch_ata_terminal(uint64_t n,uint8_t cmd,uint8_t sc,uint32_t lba,uint8_t status,uint8_t error){if(!ofci_claim_epoch_enabled()||n!=856)return;OfciClaimAtaLedger&a=singleton.ata856;a.seen++;a.ordinal=n;a.command=cmd;a.seccount=sc;a.lba=lba;a.status=status;a.error=error;a.valid=a.seen==1&&cmd==0x30&&sc==0x12&&lba==0x630&&(status&0x09)==0&&error==0;if(!a.valid)std::fprintf(stderr,"[OFCI-CLAIM-EPOCH] INVALID ATA856 seen=%llu ordinal=%llu cmd=%02x sc=%02x lba=%06x status=%02x error=%02x\n",(unsigned long long)a.seen,(unsigned long long)n,cmd,sc,lba,status,error);if(a.valid)ofci_claim_epoch_take(OFCI_CLAIM_ATA856);}
const OfciClaimEpochObserver*ofci_claim_epoch_state(){return&singleton;}
