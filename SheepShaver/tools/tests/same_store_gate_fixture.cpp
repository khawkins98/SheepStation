// Include the actual PML TU to inspect private cold-state sentinels without
// adding production test accessors or replacing its cache/initialization code.
#include "paged_mmu_live.cpp"
#include "ns_m18_same_store_observer.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
int main(int argc,char **argv) {
    assert(argc==2);
    assert(g_pml==nullptr && s_htab_fault_armed==-1);
    const auto original_cache=s_identity_page_cache[0];
    for(int i=0;i<32;++i) {
        assert(ns_m18_htab_fault_cached_level()==-1);
        auto low=ns_same_store::query_policy({0x68061414,0xf20,4,false,true,MMIO_SPAN_ABSENT,ns_m18_htab_fault_cached_level()});
        auto high=ns_same_store::query_policy({0x68061474,0x68fecf20,4,false,true,MMIO_SPAN_ABSENT,ns_m18_htab_fault_cached_level()});
        assert(low.status==ns_same_store::PolicyStatus::Decisive);
        assert(high.status==ns_same_store::PolicyStatus::Incomplete);
        assert(high.reason==ns_same_store::Reason::GateUnresolved);
    }
    assert(g_pml==nullptr && s_htab_fault_armed==-1);
    assert(!s_identity_page_cache_on && !s_identity_page_profile_on && !s_identity_page_cache_dump_registered);
    assert(!s_identity_page_hits && !s_identity_page_misses && !s_identity_page_fills);
    for(const auto &entry:s_identity_page_cache) assert(!memcmp(&entry,&original_cache,sizeof(entry)));
    if(strcmp(argv[1],"unresolved")) {
        assert(setenv("NS_M18_HTAB_FAULT",argv[1],1)==0);
        const int expected=atoi(argv[1]);assert(expected>=0 && expected<=4);
        assert(ns_m18_htab_fault_armed()==expected); // Intentional policy init control.
        assert(setenv("NS_M18_HTAB_FAULT","4",1)==0);
        for(int i=0;i<32;++i) assert(ns_m18_htab_fault_cached_level()==expected);
        assert(g_pml==nullptr && !s_identity_page_fills);
    }
    puts("same-store cached gate PASS; cold PML/cache preserved");
}
