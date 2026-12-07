/* Actual classic-heap producer output must satisfy the continuation adapter.
 * Including the existing machine fixture under a renamed main reuses its real
 * heap/header/backlink/zone setup rather than fabricating owner_ok booleans. */
#define main ns_original_extent_test_main
#include "../src/machine/test_c5_ptch_handle_extent.cpp"
#undef main
#include "../src/kpx_cpu/src/cpu/ppc/vm_caller_continuation.h"
int main() {
    Arm a(0);uint32_t mp=0,logical=0;NsC5PtchHandleExtentReceipt r;
    assert(a.run(&mp,&logical,&r)==NS_C5_PTCH_EXTENT_OK);
    assert(r.raw_size==0x7c20 && logical==0x7c10);
    assert(ns_cont_sheep_load(logical,0xd5e69250));
    assert(!ns_cont_sheep_load(r.raw_size,0xd5e69250));
    assert(!ns_cont_sheep_load(logical,0xd5e69251));
    for(unsigned correction=0;correction<256;++correction) {
        for(unsigned raw=0;raw<1024;++raw) {
            uint32_t x=0,y=0;uint32_t tag=0xaba00000u|correction;
            bool real=NsC5PtchLogicalSize(tag,raw,&x);
            int shared=ns_cont_logical_extent(tag,raw,&y);
            assert(real==bool(shared));if(real) assert(x==y);
        }
    }
    puts("vm-continuation-owner: PASS (real heap producer logical7c10, raw7c20 refused, geometry parity)");
}
