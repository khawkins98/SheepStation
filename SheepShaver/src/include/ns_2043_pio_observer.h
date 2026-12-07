/* #2043 diagnostic state only: no guest pointers, serving or MMU authority.
 * A source receipt follows the FIFO bytes actually consumed, not the next LBA
 * in the taskfile. A fresh receipt plus adjacent instructions binds one scalar
 * value to one attempted store; completion must be observed separately. */
#ifndef NS_2043_PIO_OBSERVER_H
#define NS_2043_PIO_OBSERVER_H
#include <stdint.h>

namespace ns2043 {
static const uint32_t kTargetLba = 0x9f207u;
static const unsigned kTokenCap = 8;
static const unsigned kEventCap = 64;
struct Receipt {
 uint64_t generation, token, command;
 uint32_t offset, width, value, word, device;
 uint32_t lba, word_offset;
};
struct Event { unsigned kind; Receipt receipt; }; // 1 OPEN, 2 CONSUME
struct Source {
 bool enabled, active;
 bool cdef16; // Separate fixed target; never an arbitrary guest address filter.
 uintptr_t owner;
 uint64_t generation, sectors, targets, capped, consumed, lost;
 Receipt current, last;
 Event events[kEventCap];
 unsigned count;
 void invalidate() { active=false; ++generation; last={}; }
 void record(unsigned kind, const Receipt &r) {
  if (count < kEventCap) events[count++]={kind,r}; else ++lost;
 }
 void open(uintptr_t who, uint64_t lba, unsigned device, uint64_t command,
           const uint8_t *bytes) {
  if (!enabled) return;
  invalidate(); ++sectors;
  const uint32_t target=cdef16 ? 0x9f5eeu : kTargetLba;
  const unsigned start=cdef16 ? 0xa3u : 0x12eu;
  if (lba != target || (device & 0x10u)) return;
  ++targets;
  if (targets > kTokenCap) { ++capped; return; }
  owner=who; active=true;
  current={generation,targets,command,0,512,0,
    (uint32_t(bytes[start])<<24)|(uint32_t(bytes[start+1])<<16)|
    (uint32_t(bytes[start+2])<<8)|bytes[start+3],device,target,start};
  record(1,current); // A content mismatch is evidence too; it does not gate OPEN.
 }
 void consume(uintptr_t who, unsigned offset, unsigned width, uint32_t little) {
  if (!enabled) return;
  ++generation; last={};
  if (!active || owner != who || width==0 || width>4 || offset>512-width ||
      offset >= current.word_offset+4u || offset+width <= current.word_offset) return;
  ++consumed;
  uint32_t big=0;
  for (unsigned i=0;i<width && i<4;i++) big=(big<<8)|((little>>(8*i))&0xffu);
  last=current; last.generation=generation; last.offset=offset;
  last.width=width; last.value=big;
  record(2,last);
 }
 bool fresh(uint64_t before, Receipt &out) const {
  if (!enabled || last.generation <= before || last.generation != generation ||
      !last.token || lost) return false;
  out=last; return true;
 }
};

inline bool observed_opcode(uint32_t op) {
 return op==0xa01e0000u || op==0xb01f000eu || op==0xb01f0010u ||
   op==0xb01f0002u || op==0xb01f0004u || op==0xb01f0006u;
}
struct Association {
 bool load_valid, store_valid;
 Receipt receipt;
 uint32_t load_pc, load_op, load_msr, value, store_pc, store_op, ea, msr;
 uint32_t route;
 void invalidate() { load_valid=false; store_valid=false; }
 bool load(const Receipt &r, uint32_t pc, uint32_t op, uint32_t state,
           uint32_t result) {
  invalidate(); receipt=r; load_pc=pc; load_op=op; load_msr=state; value=result;
  load_valid=op==0xa01e0000u && r.width==2 &&
    ((r.lba==kTargetLba && (r.offset==0x12eu || r.offset==0x130u)) ||
     (r.lba==0x9f5eeu && (r.offset==0xa2u || r.offset==0xa4u || r.offset==0xa6u))) &&
    result==r.value;
  return load_valid;
 }
 bool store(uint64_t generation, uint32_t pc, uint32_t op, uint32_t address,
            uint32_t state, uint32_t data) {
  const bool valid=load_valid && receipt.generation==generation &&
    load_pc<=0xfffffffbu && pc==load_pc+4u &&
    op==(0xb01f0000u|(receipt.offset&31u)) && (data&0xffffu)==value &&
    address>=receipt.offset && address<=0xfffffffdu;
  load_valid=false; store_valid=valid;
  if (valid) { store_pc=pc; store_op=op; ea=address; msr=state; route=0xffffffffu; }
  return valid;
 }
 bool complete(uint64_t generation, uint32_t pc, uint32_t op, uint32_t address) {
  const bool valid=store_valid && receipt.generation==generation && pc==store_pc &&
    op==store_op && address==ea;
  store_valid=false;
  return valid;
 }
};
}

// Production owner is dev_ata.cpp. Enabled is cached during device reset;
// reads of these observers never perform a second device or guest transaction.
extern bool ns_2043_pio_armed;
extern bool ns_2043_cdef_armed;
inline bool ns_2043_pio_enabled() { return ns_2043_pio_armed; }
uint64_t ns_2043_pio_generation();
bool ns_2043_pio_receipt(uint64_t before, ns2043::Receipt *out);
void ns_2043_pio_flush();
#endif
