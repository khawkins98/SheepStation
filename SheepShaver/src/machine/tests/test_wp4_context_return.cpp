#include <cassert>
#include <cstdio>
#include "wp4_context_return.h"
#include "wp4_context_native.h"
#include "wp4_path_census.h"
#include <cstring>
#include <initializer_list>
extern "C" { uint64_t ns_wp4_native_fault_ordinal=0; uint32_t ns_wp4_native_fault_armed=0; }
namespace wp4_ext_trial { bool active=false,context_open=false; }
using namespace wp4_context_return;

// The late fixtures use the shape and addresses from the retained 7400
// reference. The direct path substitutes the original context's load base.


struct Operand { int step; uint32_t address, value; };
constexpr uint32_t kdp = 0x0fbfe000, origin = 0x00f24fdc;
constexpr uint32_t from_tcb = 0x0fbfb4c0, from_cb = 0x0fbfb5c0;
constexpr uint32_t to_tcb = 0x0fbfbb40, first_cb = 0x0fbff400, late_cb = 0x0fbff100;
constexpr uint32_t pc = 0x6806e1a0, sp = 0x0f10c690;
constexpr unsigned length = end;
constexpr Operand path[] = {
    {save_context, from_tcb + 0x88, from_cb},
    {save_pc, from_cb + 0xfc, origin},
    {select_context, to_tcb + 0x88, first_cb},
    {publish_task, kdp - 8, to_tcb},
    {publish_initial, kdp - 0x14, first_cb},
    {publish_replacement, kdp - 0x14, late_cb},
    {replace_context, to_tcb + 0x88, late_cb},
    {load_pc, late_cb + 0xfc, pc},
    {load_sp, late_cb + 0x10c, sp},
    {publish_sp, kdp + 4, sp},
};

Sample replay(bool late, int omitted = -1, int corrupted = -1, bool repeat = false,
              bool native = false, int wrong_address = -1)
{
    Sample sample;
    sample.interrupted_pc = origin;
    for (unsigned i = 0; i < length; ++i) {
        Operand op = path[i];
        if (op.step == omitted || (!late && (op.step == publish_replacement || op.step == replace_context)))
            continue;
        if (!late && (op.step == load_pc || op.step == load_sp))
            op.address += first_cb - late_cb;
        if (op.step == wrong_address) op.address += 4;
        const auto &site = sites[op.step];
        assert(site_at(site.pc) == op.step);
        const uint32_t word = site.word ^ unsigned(op.step == corrupted);
        sample.observe(op.step, word, op.address, op.value, kdp, native);
        if (repeat && op.step == select_context)
            sample.observe(op.step, word, op.address, op.value, kdp);
    }
    return sample;
}

int main()
{
    using wp4_context_native::custody;
    const uint32_t pc0=sites[save_context].pc,op0=sites[save_context].word;
    const uint32_t native=wp4_context_native::access_word(op0);
    assert(custody(pc0,op0,native,7,7,3,3));
    assert(!custody(pc0,op0,native,7,7,3,4));
    assert(!custody(pc0,op0,native,7,8,3,3));
    assert(!custody(pc0,op0,0x94000000u,7,7,3,3));
    assert(!custody(pc0,op0^1u,native,7,7,3,3));
    assert(!custody(pc0,op0,native,UINT64_MAX,UINT64_MAX,3,3));
    assert(!custody(pc0,op0,native,7,7,UINT64_MAX,UINT64_MAX));
    wp4_context_native::note_fault();assert(ns_wp4_native_fault_ordinal==0);
    ns_wp4_native_fault_armed=1;wp4_ext_trial::active=wp4_ext_trial::context_open=true;
    wp4_context_native::note_fault();assert(ns_wp4_native_fault_ordinal==1);
    ns_wp4_native_fault_ordinal=UINT64_MAX;wp4_context_native::note_fault();
    assert(ns_wp4_native_fault_ordinal==UINT64_MAX);
    wp4_ext_trial::active=false;ns_wp4_native_fault_ordinal=2;
    wp4_context_native::note_fault();assert(ns_wp4_native_fault_ordinal==2);
    const Return late{pc, sp, to_tcb, late_cb}, direct{pc, sp, to_tcb, first_cb};
    const Sample replaced = replay(true), first = replay(false);
    assert(replaced.agrees(late));
    assert(first.agrees(direct));
    assert(replaced.interp_steps==0x3ff && !replaced.native_steps);
    assert(first.interp_steps==0x39f && !first.native_steps);
    // Synthetic native-labelled steps cover the distinct direct 0x39f mask;
    // they do not establish that JIT accesses actually retired in a guest.
    const Sample native_direct = replay(false, -1, -1, false, true);
    assert(native_direct.agrees(direct));
    assert(native_direct.native_steps == 0x39f && !native_direct.interp_steps);
    for (int step = save_context; step < end; ++step) {
        if (step == publish_replacement || step == replace_context) continue;
        assert(!replay(false, step, -1, false, true).agrees(direct));
        assert(!replay(false, -1, step, false, true).agrees(direct));
    }
    // Equal value at the wrong KDP slot must not authenticate a supplier.
    assert(!replay(false, -1, -1, false, true, publish_initial).agrees(direct));
    assert(replaced.outgoing_context == from_cb && replaced.initial_context == first_cb);
    assert(!replaced.agrees(direct) && !first.agrees(late));
    for (int step = save_context; step < end; ++step) {
        assert(!replay(true, step).agrees(late));
        assert(!replay(true, -1, step).agrees(late));
    }
    assert(!replay(true, -1, -1, true).agrees(late));
    assert(!replaced.agrees({pc + 4, sp, to_tcb, late_cb}));
    assert(!replaced.agrees({pc, sp + 4, to_tcb, late_cb}));
    assert(!replaced.agrees({pc, sp, from_tcb, late_cb}));
    Sample aborted = replaced;
    aborted.interrupted = true;
    assert(!aborted.agrees(late));
    Sample changed_kdp;
    changed_kdp.observe(save_context, sites[save_context].word, from_tcb + 0x88, from_cb, kdp);
    changed_kdp.observe(save_pc, sites[save_pc].word, from_cb + 0xfc, origin, kdp + 4);
    assert(changed_kdp.interrupted);
    assert(site_at(0x00f2448c) == -1);  // Same-task fast path has a separate PC load.
    {
        using C=wp4_path_census::Sample;
        auto emit=[](C &c,int n,uint32_t ea,uint32_t value) {
            c.observe(n,wp4_path_census::sites[n].word,ea,value,kdp);
        };
        C fast;emit(fast,0,from_tcb+0x64,0x800000);
        assert(!strcmp(fast.form(false),"fast-arrival"));
        assert(!strcmp(fast.supplier(true,false,pc,sp,false),"unknown"));
        emit(fast,1,first_cb+0xfc,pc);emit(fast,2,kdp+4,sp);
        assert(!strcmp(fast.supplier(true,false,pc,sp,false),"fast-tail-suppliers-joined"));
        assert(!strcmp(fast.supplier(true,false,pc+4,sp,false),"contradictory"));
        assert(!strcmp(fast.supplier(true,false,pc,sp+4,false),"contradictory"));
        assert(!strcmp(fast.form(true),"ambiguous"));
        for (bool scope:{false,true}) for (bool saturated:{false,true})
            if (!scope || saturated) assert(!strcmp(fast.supplier(scope,false,pc,sp,saturated),"unmeasured"));
        C missing;emit(missing,0,from_tcb+0x64,0);emit(missing,2,kdp+4,sp);
        assert(!strcmp(missing.supplier(true,false,pc,sp,false),"unknown"));
        C reorder;emit(reorder,1,first_cb+0xfc,pc);assert(reorder.invalid);
        C duplicate=fast;emit(duplicate,0,from_tcb+0x64,0);assert(duplicate.invalid);
        C wrong_sp;emit(wrong_sp,0,from_tcb+0x64,0);emit(wrong_sp,1,first_cb+0xfc,pc);emit(wrong_sp,2,kdp+8,sp);
        assert(!strcmp(wrong_sp.supplier(true,false,pc,sp,false),"contradictory"));
        fast.refused=8;assert(!strcmp(fast.supplier(true,false,pc,sp,false),"unmeasured"));
    }
    std::puts("WP4 return context: direct and replacement joins PASS; incomplete and mismatched joins refuse");
    return 0;
}
