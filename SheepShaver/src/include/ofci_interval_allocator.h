#ifndef NS_OFCI_INTERVAL_ALLOCATOR_H
#define NS_OFCI_INTERVAL_ALLOCATOR_H
#include "ofci_effect_authority.h"
#include <stddef.h>
#include <stdlib.h>
#include <limits.h>
namespace newsheep {
/* Pure bounded interval ownership, NOT an MMU or a RAM allocator. Admission
 * asserts the engine has reserved this virtual arena with genuine backing and
 * supplied every exclusion. No default arena, identity mapping or byte seeding.
 * Fixed storage makes publication/cancellation allocation-free after delivery. */
class OfIntervalAllocator {
public:
    struct Range { uint32_t address, size; };
    static const unsigned capacity=256;
    OfIntervalAllocator()=default;
    OfIntervalAllocator(const OfIntervalAllocator&)=delete;
    OfIntervalAllocator& operator=(const OfIntervalAllocator&)=delete;
    bool admit(uint32_t base,uint64_t limit,const Range *excluded,size_t count) {
        if(admitted_ || !base || limit>UINT64_C(0x100000000) || base>=limit ||
           count>capacity || (count&&!excluded)) return false;
        for(size_t i=0;i<count;++i) {
            uint64_t end=uint64_t(excluded[i].address)+excluded[i].size;
            if(!excluded[i].size || excluded[i].address<base || end>limit) return false;
            for(size_t j=0;j<i;++j) if(overlap(excluded[i],excluded[j])) return false;
        }
        base_=base;limit_=limit;
        for(size_t i=0;i<count;++i) slots_[i]={excluded[i],true,true};
        admitted_=true;return true;
    }
    of_ci_effect_authority authority() { return {this,available,prepare,finish}; }
    bool owns(uint32_t address,uint32_t size) const {
        for(const auto &s:slots_) if(s.used&&!s.excluded&&s.range.address==address&&s.range.size==size) return true;
        return false;
    }
private:
    struct Slot { Range range; bool used,excluded;
        Slot(Range r={0,0},bool u=false,bool e=false):range(r),used(u),excluded(e) {}
    };
    Slot slots_[capacity];
    bool admitted_=false,pending_=false,releasing_=false;
    uint32_t base_=0;uint64_t limit_=0,serial_=0;
    unsigned selected_=0;Range candidate_{0,0};
    static bool overlap(Range a,Range b) {
        return a.address<uint64_t(b.address)+b.size && b.address<uint64_t(a.address)+a.size;
    }
    static bool available(void *p,of_ci_effect_kind k) {
        auto &s=*static_cast<OfIntervalAllocator*>(p);
        return s.admitted_&&(k==OF_EFFECT_CLAIM||k==OF_EFFECT_RELEASE);
    }
    static int prepare(void *p,of_ci_effect_kind k,uint32_t address,uint32_t size,
                       uint32_t align,uint32_t *out,uint64_t *ticket) {
        auto &s=*static_cast<OfIntervalAllocator*>(p);
        if(!out||!ticket||!available(p,k)||s.pending_||!size||s.serial_==UINT64_MAX) return 1;
        unsigned index=capacity;
        if(k==OF_EFFECT_RELEASE) {
            for(unsigned i=0;i<capacity;++i) if(s.slots_[i].used&&!s.slots_[i].excluded&&
                s.slots_[i].range.address==address&&s.slots_[i].range.size==size) {index=i;break;}
            if(index==capacity) return 1;
        } else {
            // IEEE1275 6.3.2.4 rounds nonzero alignment up to a power of two.
            // Compute in 64 bits so align>2^31 cannot wrap into a small boundary.
            uint64_t boundary=1;
            while(boundary<align) boundary<<=1;
            for(unsigned i=0;i<capacity;++i) if(!s.slots_[i].used) {index=i;break;}
            if(index==capacity) return 1;
            uint64_t candidate=align?((uint64_t(s.base_)+boundary-1)&~(boundary-1)):address;
            for(;;) {
                if(candidate<s.base_||candidate+size>s.limit_||candidate>=UINT32_MAX) return 1;
                uint64_t next=candidate;
                for(const auto &x:s.slots_) if(x.used&&overlap({uint32_t(candidate),size},x.range)) {
                    if(!align) return 1;
                    uint64_t end=uint64_t(x.range.address)+x.range.size;
                    uint64_t after=(end+boundary-1)&~(boundary-1);
                    if(after>next) next=after;
                }
                if(next==candidate) break;
                candidate=next;
            }
            address=uint32_t(candidate);
        }
        s.selected_=index;s.candidate_={address,size};s.releasing_=k==OF_EFFECT_RELEASE;
        s.pending_=true;*ticket=++s.serial_;*out=address;return 0;
    }
    static void finish(void *p,uint64_t ticket,bool delivered) {
        auto &s=*static_cast<OfIntervalAllocator*>(p);
        if(!s.pending_||ticket!=s.serial_) abort(); // Trusted protocol violation.
        if(delivered) {
            if(s.releasing_) s.slots_[s.selected_]=Slot{};
            else s.slots_[s.selected_]={s.candidate_,true,false};
        }
        s.pending_=false;
    }
};
}
#endif
