/* #2043 observer controls, from retained T v02.27 instructions. These are
 * evidence boundaries, not permission to execute or translate guest memory. */
#ifndef NS_2043_CDEF_OBSERVER_H
#define NS_2043_CDEF_OBSERVER_H
#include <stdint.h>
namespace ns2043 {
inline uint32_t cdef_opcode(uint32_t pc) {
 switch (pc) {
 case 0x3f8b6778u: return 0x38a00000u; // uncompressed resource length path
 case 0x3f8b6798u: return 0x38210040u;
 case 0x3f8b6620u: return 0x4800b2c5u; // PBRead call
 case 0x3f8b6624u: return 0x80410014u;
 case 0x6806ab18u: return 0x7c7084aau; // lswi r3,r16,16
 case 0x6806ab1cu: return 0x3a100010u;
 case 0x6806ab20u: return 0x7c7185aau; // stswi r3,r17,16
 case 0x6806ab24u: return 0x3a310010u;
 case 0x3f8b6818u: return 0x2c030000u; // r4 is actual length loaded from slot
 case 0x3f8b6828u: return 0x80410014u; // NewHandle returned in r3
 case 0x3f8b73d4u: return 0x935b0008u; // stw r26,8(r27)
 case 0x3f8b73d8u: return 0x382100d0u;
 default: return 0;
 }
}
// The Resource Manager's handle decision is a different path from the
// length/PIO producer. Keep its exact retained v02.27 opcodes separate so an
// unrelated CDEF candidate cannot be mistaken for a paired decision call.
inline uint32_t cdef_decision_opcode(uint32_t pc) {
 switch (pc) {
 case 0x3f8b72acu: return 0x2c190000u; // saved ResLoad test
 case 0x3f8b72c0u: return 0x2c1b0000u; // post-lwz pointee test
 case 0x3f8b72c8u: return 0x38a10038u; // load/length route
 case 0x3f8b73a8u: return 0x409a0010u; // ResLoad-off route
 case 0x3f8b73b4u: return 0x90610038u; // optional returned handle
 case 0x3f8b73b8u: return 0x7f03c378u; // common continuation
 case 0x3f8b73d4u: return 0x935b0008u; // resource reference store
 case 0x3f8b73d8u: return 0x382100d0u; // completed successor
 default: return 0;
 }
}
// Odd offset $a3 needs all three halfwords. Do not collapse this into two
// matching values: two zero words could otherwise stand in for a missing load.
struct CdefPio {
 uint64_t token;
 uint32_t sector, mask;
 bool refused;
 void add(uint64_t t, uint32_t ea, uint32_t offset) {
  if (!t || (offset!=0xa2u && offset!=0xa4u && offset!=0xa6u) || ea<offset) {
   refused=true; return;
  }
  if (t!=token) { token=t; sector=ea-offset; mask=0; refused=false; }
  const uint32_t bit=1u<<((offset-0xa2u)/2u);
  if (sector!=ea-offset || (mask&bit)) { refused=true; return; }
  mask|=bit;
 }
 bool matches(uint32_t source, uint64_t after=0) const {
  return !refused && token>after && mask==7u && sector<=0xffffff5cu && source==sector+0xa3u;
 }
};
}
#endif
