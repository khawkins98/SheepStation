#ifndef NS_LOADER_READ_OBSERVER_H
#define NS_LOADER_READ_OBSERVER_H
#include <stdint.h>
namespace nsloader {
// Exact media v02.28 interpreter-table entries, not a generic r24 PC rule.
inline bool site(uint32_t pc) {
 return pc==0x6806d7acu || pc==0x680d0010u || pc==0x680d0018u || pc==0x680b0040u;
}
inline uint32_t opcode(uint32_t pc) {
 return pc==0x680b0040u ? 0xaf780008u :
  (pc==0x680d0010u || pc==0x680d0018u ? 0x807f0720u : 0u);
}
}
#endif
