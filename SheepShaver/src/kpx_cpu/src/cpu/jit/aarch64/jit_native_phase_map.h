#ifndef NEWSHEEP_JIT_NATIVE_PHASE_MAP_H
#define NEWSHEEP_JIT_NATIVE_PHASE_MAP_H
#include <stdint.h>
#include <stdio.h>

struct NsJitNativeExtent {
 uint64_t start, end;
 uint32_t guest_pc, n_insns;
};

/* CPU-owned value snapshots: neither output nor readers may revisit live pools.
 * Endpoint union can miss transient/canonical bodies; absence is UNKNOWN. */
template<unsigned Capacity> struct NsJitNativeEndpoint {
 NsJitNativeExtent rows[Capacity];
 uint64_t epoch=0, requested_epoch=0, observed_applied_epoch=0, generation_before=0, generation_after=0;
 uint64_t monotonic_ns=0, capture_end_ns=0, cpu_thread_id=0;
 uint64_t arena_base=0, arena_end=0, write_cursor=0;
 unsigned max_insns=0, count=0, examined=0, excluded=0, invalid=0;
 bool captured=false, clock_valid=false, thread_valid=false, pool_live=false, overflow=false;
 void reset() {
  epoch=requested_epoch=observed_applied_epoch=generation_before=generation_after=monotonic_ns=capture_end_ns=cpu_thread_id=0;
  arena_base=arena_end=write_cursor=0;
  max_insns=count=examined=excluded=invalid=0;
  captured=clock_valid=thread_valid=pool_live=overflow=false;
 }
 void arena(uint64_t base,uint64_t end,uint64_t cursor,unsigned limit) {
  arena_base=base; arena_end=end; write_cursor=cursor; max_insns=limit;
 }
 bool arena_valid() const {
  return arena_base && arena_base<=write_cursor && write_cursor<=arena_end &&
         arena_base<arena_end && !((arena_base|arena_end|write_cursor)&3) && max_insns;
 }
 void add(uint64_t start,uint64_t end,uint32_t pc,int n,bool complete) {
  ++examined;
  if (!start || !complete) { ++excluded; return; }
  // A malformed live owner cannot certify any sampled host address.
  if (!arena_valid() || end<=start || start<arena_base || end>write_cursor ||
      ((start|end|pc)&3) || n<=0 || (unsigned)n>max_insns) { ++invalid; return; }
  if (count==Capacity) { overflow=true; return; }
  rows[count++]={start,end,pc,(uint32_t)n};
 }
 void format(FILE *f) const {
  fprintf(f,"{\"captured\":%s,\"epoch\":%llu,\"cpuCaptureEpoch\":%llu,"
    "\"observedAppliedEpoch\":%llu,\"requestedEpoch\":%llu,\"generationBefore\":%llu,\"generationAfter\":%llu,"
    "\"captureBeginNs\":%llu,\"captureEndNs\":%llu,\"cpuThreadId\":%llu,"
    "\"threadValid\":%s,\"clockValid\":%s,\"poolLive\":%s,"
    "\"arenaBase\":%llu,\"arenaEnd\":%llu,\"writeCursor\":%llu,\"maxBlockInsns\":%u,"
    "\"liveCount\":%u,\"examined\":%u,\"excluded\":%u,\"invalid\":%u,\"overflow\":%s,\"rows\":[",
    captured?"true":"false",(unsigned long long)epoch,(unsigned long long)epoch,
    (unsigned long long)observed_applied_epoch,(unsigned long long)requested_epoch,(unsigned long long)generation_before,
    (unsigned long long)generation_after,(unsigned long long)monotonic_ns,
    (unsigned long long)capture_end_ns,(unsigned long long)cpu_thread_id,thread_valid?"true":"false",
    clock_valid?"true":"false",pool_live?"true":"false",(unsigned long long)arena_base,(unsigned long long)arena_end,
    (unsigned long long)write_cursor,max_insns,count,examined,excluded,invalid,
    overflow?"true":"false");
  for(unsigned i=0;i<count;++i) {
   const auto &r=rows[i];
   fprintf(f,"%s{\"start\":%llu,\"end\":%llu,\"guestPc\":%u,\"nInsns\":%u}",
    i?",":"",(unsigned long long)r.start,(unsigned long long)r.end,r.guest_pc,r.n_insns);
  }
  fputs("]}",f);
 }
};
template<unsigned Capacity> struct NsJitNativePhaseMap {
 bool armed=false;
 NsJitNativeEndpoint<Capacity> start, stop;
 void initialize(bool enabled) { armed=enabled; begin(); }
 void begin() { start.reset(); stop.reset(); }
 void format(FILE *f,unsigned pid,bool automatic,uint64_t requested,
             uint64_t applied,int phase_state) const {
  fprintf(f,"{\"schema\":1,\"pid\":%u,\"capacity\":%u,\"coverage\":\"legacy-live-endpoint-union\","
   "\"dumpRequestedEpoch\":%llu,\"dumpAppliedEpoch\":%llu,\"dumpPhaseState\":%d,"
   "\"clock\":\"CLOCK_MONOTONIC\",\"boundary\":\"%s\",\"state\":\"%s\",\"transients\":\"UNKNOWN\","
   "\"canonical\":\"EXCLUDED\",\"start\":",pid,Capacity,(unsigned long long)requested,(unsigned long long)applied,phase_state,automatic?"automatic":"rpc",
   stop.captured?"frozen":start.captured?"active":"idle");
  start.format(f);fputs(",\"stop\":",f);stop.format(f);fputs("}\n",f);
 }
};
#endif
