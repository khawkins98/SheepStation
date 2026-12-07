#ifndef NS_CHRP_RELOCATED_ENTRY_RECEIPT_H
#define NS_CHRP_RELOCATED_ENTRY_RECEIPT_H

#include <stdint.h>
#include <stdio.h>
#include <string>

enum NsChrpRelocatedEntryOutcome {
 NS_CHRP_RELOCATED_INCOMPLETE, NS_CHRP_RELOCATED_DIVERGED, NS_CHRP_RELOCATED_MATCHED
};
enum NsChrpRelocatedEntryMode {
 NS_CHRP_RELOCATED_DISABLED, NS_CHRP_RELOCATED_ON, NS_CHRP_RELOCATED_OFF
};
struct NsChrpRelocatedEntryTuple {
 uint32_t pc, r4, r9, staging_base, expected_pc;
 uint32_t r4_word0, r4_page_size;
 uint32_t r9_word0, r9_word4, r9_word8, r9_magic;
 uint32_t r4_refusal, r9_refusal;
 unsigned lane;
 bool r4_valid, r9_valid;
};
struct NsChrpRelocatedEntryReceipt {
 bool observed, duplicate_seen, unsupported_lane;
 unsigned duplicate_count;
 NsChrpRelocatedEntryTuple first, duplicate;
 NsChrpRelocatedEntryReceipt() { reset(false); }
 void reset(bool unsupported) {
  observed=duplicate_seen=false; unsupported_lane=unsupported; duplicate_count=0;
  first={}; duplicate={};
 }
 void observe(const NsChrpRelocatedEntryTuple &v) {
  if (!observed) { observed=true; first=v; return; }
  if (!duplicate_seen) { duplicate_seen=true; duplicate=v; }
  if (duplicate_count != ~0u) ++duplicate_count;
 }
 NsChrpRelocatedEntryOutcome outcome() const {
  if (!observed) return NS_CHRP_RELOCATED_INCOMPLETE;
  if (unsupported_lane || duplicate_seen || !first.r4_valid || !first.r9_valid)
   return NS_CHRP_RELOCATED_DIVERGED;
  return NS_CHRP_RELOCATED_MATCHED;
 }
};
typedef uint32_t (*NsChrpRelocatedRead32)(uint32_t, void *);
struct NsChrpRelocatedEntryController {
 NsChrpRelocatedEntryMode mode;
 bool unsupported_lane, off_observed;
 unsigned read_count;
 NsChrpRelocatedEntryReceipt receipt;
 NsChrpRelocatedEntryController() { reset(NS_CHRP_RELOCATED_DISABLED,false); }
 void reset(NsChrpRelocatedEntryMode m, bool unsupported) {
  mode=m; unsupported_lane=unsupported; off_observed=false; read_count=0;
  receipt.reset(unsupported);
 }
 uint32_t read(NsChrpRelocatedRead32 fn, void *ctx, uint32_t addr) {
  ++read_count; return fn(addr,ctx);
 }
 bool observe(uint32_t pc, uint32_t r4, uint32_t r9, uint32_t base,
              uint32_t expected_pc, unsigned lane, uint32_t ram_size,
              NsChrpRelocatedRead32 read32, void *ctx) {
  if (mode==NS_CHRP_RELOCATED_DISABLED || unsupported_lane || pc!=expected_pc)
   return false;
  if (mode==NS_CHRP_RELOCATED_OFF) {
   if (off_observed) return false;
   off_observed=true; return true;
  }
  NsChrpRelocatedEntryTuple v={};
  v.pc=pc; v.r4=r4; v.r9=r9; v.staging_base=base; v.expected_pc=expected_pc; v.lane=lane;
  if (receipt.observed) { receipt.observe(v); return false; }
  receipt.observe(v);
  enum { REF_ALIGN=1, REF_BOUNDS=2, REF_ZERO=4, REF_PAGE=8, REF_MAGIC=16,
         REF_BASE=32, REF_FUNCTIONS=64 };
  if (r4&3u) receipt.first.r4_refusal|=REF_ALIGN;
  if (r4>ram_size || ram_size-r4<0x60u) receipt.first.r4_refusal|=REF_BOUNDS;
  if (!receipt.first.r4_refusal) {
   receipt.first.r4_word0=read(read32,ctx,r4);
   receipt.first.r4_page_size=read(read32,ctx,r4+0x10u);
   if (!receipt.first.r4_word0) receipt.first.r4_refusal|=REF_ZERO;
   const uint32_t page=receipt.first.r4_page_size;
   if (page<0x1000u || page>0x10000u || (page&(page-1u))) receipt.first.r4_refusal|=REF_PAGE;
  }
  receipt.first.r4_valid=receipt.first.r4_refusal==0;
  if (r9&3u) receipt.first.r9_refusal|=REF_ALIGN;
  if (r9>ram_size || ram_size-r9<0xc0u) receipt.first.r9_refusal|=REF_BOUNDS;
  if (!receipt.first.r9_refusal) {
   receipt.first.r9_word0=read(read32,ctx,r9);
   receipt.first.r9_word4=read(read32,ctx,r9+4u);
   receipt.first.r9_word8=read(read32,ctx,r9+8u);
   receipt.first.r9_magic=read(read32,ctx,r9+0x70u);
   if (receipt.first.r9_magic!=0x486e666fu) receipt.first.r9_refusal|=REF_MAGIC;
   if (receipt.first.r9_word0!=base) receipt.first.r9_refusal|=REF_BASE;
   if (!receipt.first.r9_word4 || !receipt.first.r9_word8) receipt.first.r9_refusal|=REF_FUNCTIONS;
  }
  receipt.first.r9_valid=receipt.first.r9_refusal==0;
  return true;
 }
};
static inline const char *NsChrpRelocatedEntryOutcomeName(NsChrpRelocatedEntryOutcome v) {
 return v==NS_CHRP_RELOCATED_INCOMPLETE ? "INCOMPLETE" :
        v==NS_CHRP_RELOCATED_DIVERGED ? "DIVERGED" : "MATCHED";
}
static inline const char *NsChrpRelocatedLaneName(unsigned lane) {
 return lane==1 ? "LEGACY_NATIVE_JIT" : lane==2 ? "CACHED_INTERPRETER" : "UNSUPPORTED";
}
static inline std::string NsChrpRelocatedEntryRender(const NsChrpRelocatedEntryReceipt &r) {
 char b[512];
 snprintf(b,sizeof b,"[CHRP-RELOCATED-ENTRY] outcome=%s frozen=1 observed=%u duplicate_count=%u "
          "unsupported_lane=%u ",
          NsChrpRelocatedEntryOutcomeName(r.outcome()),r.observed?1u:0u,r.duplicate_count,
          r.unsupported_lane?1u:0u);
 std::string out=b;
 if (r.observed) {
  snprintf(b,sizeof b,"first={observed=1,pc=%08x,lane=%s,r4=%08x,r9=%08x,staging_base=%08x,"
           "expected_pc=%08x,r4_valid=%u,r4_refusal=%08x,r4_word0=%08x,r4_page_size=%08x,"
           "r9_valid=%u,r9_refusal=%08x,r9_word0=%08x,r9_word4=%08x,r9_word8=%08x,r9_magic=%08x}",
           r.first.pc,NsChrpRelocatedLaneName(r.first.lane),r.first.r4,r.first.r9,
           r.first.staging_base,r.first.expected_pc,r.first.r4_valid?1u:0u,r.first.r4_refusal,
           r.first.r4_word0,r.first.r4_page_size,r.first.r9_valid?1u:0u,r.first.r9_refusal,
           r.first.r9_word0,r.first.r9_word4,r.first.r9_word8,r.first.r9_magic);
  out+=b;
 } else out+="first={observed=0}";
 if (r.duplicate_seen) {
  snprintf(b,sizeof b," duplicate={observed=1,pc=%08x,lane=%s,r4=%08x,r9=%08x}",
           r.duplicate.pc,NsChrpRelocatedLaneName(r.duplicate.lane),r.duplicate.r4,r.duplicate.r9);
  out+=b;
 } else out+=" duplicate={observed=0}";
 return out;
}
/* The production atexit owner and subprocess fixture share this emit-once
 * boundary. A second cleanup path cannot duplicate or rewrite the first packet. */
static inline bool NsChrpRelocatedEntryWriteOnce(const NsChrpRelocatedEntryReceipt &r,
                                                 bool *emitted, FILE *stream) {
 if (!emitted || *emitted || !stream) return false;
 *emitted=true;
 const std::string packet=NsChrpRelocatedEntryRender(r);
 fprintf(stream,"%s\n",packet.c_str());
 fflush(stream);
 return true;
}
#endif
