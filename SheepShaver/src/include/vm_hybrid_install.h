#ifndef NS_VM_HYBRID_INSTALL_H
#define NS_VM_HYBRID_INSTALL_H
#include <stdint.h>
#include <limits>

// Host-only authority for one positively patched load per boot. A successful
// later load cannot undo an earlier unknown/unpatched VM activation opportunity.
// This records installation, not queue readiness or the guest's eventual state.
class NSVMHybridInstall {
 uint64_t serial_=0, pending_=0, token_=0;
 bool attempted_=false, tainted_=false;
 uint64_t next() {
  if(serial_==std::numeric_limits<uint64_t>::max()) { tainted_=true;return 0; }
  return ++serial_;
 }
public:
 void reset() { pending_=token_=0;attempted_=tainted_=false; }
 void unknown() { tainted_=true;pending_=token_=0; }
 uint64_t begin() {
  if(attempted_ || tainted_) { unknown();return 0; }
  attempted_=true;pending_=next();return pending_;
 }
 void installed(uint64_t attempt) {
  if(!attempt || attempt!=pending_ || tainted_) { unknown();return; }
  token_=attempt;pending_=0;
 }
 void abandon(uint64_t attempt) { if(attempt && pending_==attempt) unknown(); }
 uint64_t token() const { return tainted_?0:token_; }
 uint64_t pending() const { return pending_; }
 unsigned state() const { return unsigned(attempted_) | (unsigned(tainted_)<<1) |
  (unsigned(pending_!=0)<<2) | (unsigned(token_!=0)<<3); }
};
#endif
