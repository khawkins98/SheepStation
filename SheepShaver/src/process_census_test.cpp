// Offline contract/ABI tests, not evidence of a returning VM-on guest trap.
#include "cpu_emulation.h" // uitest flat-memory adapter
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>
uint8 *MOCK_RAM = nullptr;
uint32 RAMBase = 0, RAMSize = 0x100000;
static void WriteMacInt16(uint32 a, uint16 v) { MOCK_RAM[a] = v >> 8; MOCK_RAM[a+1] = v; }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, v >> 16); WriteMacInt16(a+2, v); }
static void Host2Mac_memcpy(uint32 a, const void *p, size_t n) { std::memcpy(MOCK_RAM+a, p, n); }
struct M68kRegisters { uint32 d[8], a[8]; };
static uint32 scratch_top = 0x80000;
static unsigned scratch_allocations = 0;
#define THUNKS_H // Substitute allocation only; include the actual production guest adapter.
class SheepVar {
    uint32 start, size;
public:
    explicit SheepVar(uint32 n) : start(scratch_top), size((n+3)&~3u) { scratch_top += size; ++scratch_allocations; }
    ~SheepVar() { assert(scratch_top == start+size); scratch_top = start; }
    uint32 addr() const { return start; }
};
static uint32 proc_top = 0x90000;
static uint32 SheepProc(const uint8 *p, uint32 n) {
    uint32 out = proc_top; proc_top += (n+3)&~3u;
    Host2Mac_memcpy(out,p,n); return out;
}
static void Execute68k(uint32, M68kRegisters *);
#include "hle_guest_span.h"
#include "vm_guest_buffer.h"
static unsigned dserr_read_checks = 0;
static int dserr_deny_mode = 0; // 0=readable, 1=deny-all, 2=deny-2nd-read-only, 3=deny-1st-read-only
extern "C" uint8_t *ns_hle_guest_span_access(int site, uint32_t a, uint32_t n, int access) {
    assert(site == NS_HLE_SITE_E2E_OBSERVER && access == VMGB_ACCESS_READ);
    ++dserr_read_checks;
    if (a == 0x0af0u && n == 2u) {
        if (dserr_deny_mode == 1) return nullptr;
        if (dserr_deny_mode == 2 && (dserr_read_checks & 1u) == 0u) return nullptr;
        if (dserr_deny_mode == 3 && (dserr_read_checks & 1u) == 1u) return nullptr;
    }
    return uint64_t(a) + n <= RAMSize ? MOCK_RAM + a : nullptr;
}
#define NS_PROCESS_CENSUS_DIAG_TEST 1
#include "process_census_guest.h"
using namespace ns_process_census;

static PSN serial(uint32 low) { PSN p; p.low=low; return p; }
static Process process(uint32 low) {
    Process p; p.psn=serial(low); p.name=low==100 ? "Finder" : "Adobe Photoshop 7.0";
    p.file_name=p.name; p.type=0x4150504c; p.signature=0x54455354;
    p.volume=-1; p.parent_id=42; p.launch_date=1234; return p;
}
struct Fake : API {
    std::vector<Process> entries = {process(100), process(200)};
    int current_error=0, front_error=0, next_error=0, info_error=0;
    bool duplicate=false, invalid=false, mismatched=false, nonnil_end=false, noncanonical=false;
    unsigned calls=0; uint32 tick=100;
    uint32_t ticks() override { return tick++; }
    int16_t current(PSN &p) override { p=serial(100); return current_error; }
    int16_t front(PSN &p) override { p=serial(100); return front_error; }
    int16_t next(PSN &p) override {
        ++calls;
        if (next_error) return next_error;
        if (noncanonical) { p=serial(2); return 0; }
        if (duplicate) { p=serial(100); return 0; }
        if (calls>entries.size()) { if (!nonnil_end) p=PSN(); return proc_not_found; }
        p=entries[calls-1].psn; return 0;
    }
    int16_t info(const PSN &p, Process &out, bool &valid) override {
        out=process(mismatched ? 999 : p.low); valid=!invalid; return info_error;
    }
};

// Independent small 68k executor: decode the actual production bytes, model
// Pascal's documented callee cleanup at A88F, and assert the original SP at RTS.
// The trap response is a TEST DOUBLE. It cannot prove the real OS returns.
static unsigned trap_calls=0, execute_calls=0;
static bool leave_result=false, corrupt_info=false, corrupt_guard=false;
static std::vector<unsigned> diag_kinds;
static std::vector<unsigned> diag_selectors;
static unsigned rts_controls = 0;
static bool diag_refuse = false, diag_authenticate = true;
static bool diag_refuse_query=false, diag_authenticate_query=true;
static unsigned diag_refuse_selector=0, diag_unauthenticated_selector=0;
static uint32 diag_code=0, diag_size=0, diag_scratch=0, diag_span=0;
extern "C" bool ns_process_census_diag_begin(unsigned kind, uint32 code, uint32 size,
    uint32 scratch, uint32 span, unsigned selector) {
    assert(ns_process_census_diag_request(kind,selector,code,size,scratch,span));
    if (kind==1) { diag_code=code; diag_size=size; diag_scratch=scratch; diag_span=span; }
    if (kind==1 && span==240) {
        const auto bytes=guest_full_query_thunk(selector);
        assert(size==bytes.size() && !std::memcmp(MOCK_RAM+code,bytes.data(),size));
    }
    diag_kinds.push_back(kind); diag_selectors.push_back(selector);
    return !diag_refuse && !(kind==1 && (diag_refuse_query || selector==diag_refuse_selector));
}
extern "C" bool ns_process_census_diag_end(void) {
    return diag_authenticate && (diag_kinds.back()!=1 ||
        (diag_authenticate_query && diag_selectors.back()!=diag_unauthenticated_selector));
}
static unsigned alloc_calls=0, dispose_calls=0;
static int16 alloc_memerr=0, dispose_memerr=0, query_error=0;
static uint32 allocation_ptr=0x60000, allocation_size=0;
static unsigned full_count=2, export_inquery=0, front_psn=100;
static int full_error_selector=0, bad_info_field=0, bad_guard_byte=-1, export_fail_chunk=-1;
static int export_drop_register=0;
static bool full_bad_a2=false;
static bool full_duplicate=false, full_bad_end=false, full_missing_current=false, full_post_error=false;

static bool allocated=false, psn_guard_bad=false, psn_unwritten=false, psn_half_written=false;
static void guest_range(uint32 a, unsigned n) {
    assert(allocated && a>=allocation_ptr && uint64_t(a)+n<=uint64_t(allocation_ptr)+allocation_size);
    assert(uint64_t(0x60000)+(a-allocation_ptr)+n<=RAMSize);
}
// Guest accesses deliberately support a nonidentity pointer above flat RAM.
// A production host-side ReadMac/Mac2HostAddr on that Ptr cannot pass this case.
static uint32 guest_addr(uint32 a, unsigned n=1) {
    if (allocated && a>=allocation_ptr && uint64_t(a)+n<=uint64_t(allocation_ptr)+allocation_size)
        return 0x60000+(a-allocation_ptr);
    assert(uint64_t(a)+n<=RAMSize); return a;
}
static uint32 guest_read32(uint32 a) { return ReadMacInt32(guest_addr(a,4)); }
static uint16 guest_read16(uint32 a) { return ReadMacInt16(guest_addr(a,2)); }
static void guest_write32(uint32 a,uint32 v) { WriteMacInt32(guest_addr(a,4),v); }
static void guest_write16(uint32 a,uint16 v) { WriteMacInt16(guest_addr(a,2),v); }
static void pstr(uint32 a, const std::string &s) {
    MOCK_RAM[guest_addr(a)]=s.size(); Host2Mac_memcpy(guest_addr(a+1,s.size()),s.data(),s.size());
}
static void Execute68k(uint32 pc, M68kRegisters *r) {
    ++execute_calls;
    if (ReadMacInt16(pc) == 0x4e75) ++rts_controls;
    uint32 sp=0x70000;
    const bool exporting=guest_read16(pc)==0x2218;
    if (exporting) {
        const unsigned chunk=export_inquery++;
        if (static_cast<int>(chunk)==export_fail_chunk) return; // incomplete guest export
    }
    auto push16=[&](uint16 v) { sp-=2; guest_write16(sp,v); };
    auto push32=[&](uint32 v) { sp-=4; guest_write32(sp,v); };
    const uint32 original_a2=r->a[2];
    for (unsigned steps=0; steps<256; ++steps) {
        uint16 op=guest_read16(pc); pc+=2;
        switch (op) {
        case 0x3f3c: push16(guest_read16(pc)); pc+=2; break;
        case 0x2f08: push32(r->a[0]); break;
        case 0x2f09: push32(r->a[1]); break;
        case 0x2f0a: push32(r->a[2]); break;
        case 0x2448: r->a[2]=r->a[0]; break;
        case 0x204a: r->a[0]=r->a[2]; break;
        case 0x7205: r->d[1]=5; break;
        case 0x723b: r->d[1]=59; break;
        case 0x41ea: case 0x43ea: {
            r->a[(op>>9)&7]=r->a[2]+static_cast<int16>(guest_read16(pc)); pc+=2; break;
        }
        case 0x2082: guest_range(r->a[0],4); guest_write32(r->a[0],r->d[2]); break;
        case 0x2143: {
            uint32 a=r->a[0]+static_cast<int16>(guest_read16(pc)); pc+=2;
            guest_range(a,4); guest_write32(a,r->d[3]); break;
        }
        case 0x22bc:
            guest_range(r->a[1],4); guest_write32(r->a[1],guest_read32(pc)); pc+=4; break;
        case 0x2348: {
            uint32 a=r->a[1]+static_cast<int16>(guest_read16(pc)); pc+=2;
            guest_range(a,4); guest_write32(a,r->a[0]); break;
        }
        case 0x2218: case 0x2418: case 0x2618: case 0x2818: case 0x2a18: case 0x2c18:
            guest_range(r->a[0],4); r->d[(op>>9)&7]=guest_read32(r->a[0]); r->a[0]+=4; break;
        case 0x20fc:
            guest_range(r->a[0],4);
            guest_write32(r->a[0],guest_read32(pc)); pc+=4; r->a[0]+=4; break;
        case 0x51c9: {
            const int16 displacement=static_cast<int16>(guest_read16(pc));
            uint16 count=static_cast<uint16>(r->d[1]-1);
            r->d[1]=(r->d[1]&0xffff0000)|count;
            pc += count!=0xffff ? displacement : 2; break;
        }
        case 0x221a: case 0x241a: case 0x261a: case 0x281a: case 0x2a1a: case 0x2c1a:
            guest_range(r->a[2],4);
            r->d[(op>>9)&7]=guest_read32(r->a[2]); r->a[2]+=4; break;
        case 0x245f: r->a[2]=guest_read32(sp); sp+=4; break;
        case 0x3238:
            assert(guest_read16(pc)==0x0220); pc+=2;
            r->d[1]=(r->d[1]&0xffff0000)|guest_read16(0x0220); break;
        case 0xa71e:
            ++alloc_calls; assert((r->d[0]==24 || r->d[0]==240) && !allocated && r->a[0]==0);
            allocation_size=r->d[0];
            r->a[0]=allocation_ptr; allocated=!alloc_memerr && allocation_ptr && !(allocation_ptr&3) &&
                uint64_t(allocation_ptr)+allocation_size<=UINT64_C(0x100000000);
            r->d[0]=0x12345678; // D0 is deliberately NOT the Memory Manager status.
            guest_write16(0x0220,static_cast<uint16>(alloc_memerr)); break;
        case 0xa01f:
            ++dispose_calls; assert(allocated && r->a[0]==allocation_ptr);
            allocated=false; r->d[0]=0x87654321;
            guest_write16(0x0220,static_cast<uint16>(dispose_memerr)); break;
        case 0x70ff: r->d[0]=0xffffffff; break;
        case 0x2f00: push32(r->d[0]); break;
        case 0x301f: r->d[0]=(r->d[0]&0xffff0000)|guest_read16(sp); sp+=2; break;
        case 0x4e75:
            assert(sp==0x70000 && r->a[2]==original_a2);
            if (exporting && export_drop_register) r->d[export_drop_register]=0xdeadbeefu;
            if (!exporting && allocated && allocation_size==240 && full_bad_a2) r->a[2]=1;
            return;
        case 0xa88f: {
            ++trap_calls; export_inquery=0;
            const bool full=allocated && allocation_size==240;
            uint16 sel=guest_read16(sp);
            assert(sel>=0x37 && sel<=0x3a);
            const unsigned args=(sel==0x39 || sel==0x3a) ? 2 : 1;
            uint32 psn=guest_read32(sp+2+(args-1)*4);
            assert(psn==r->a[0]);
            int16 err=sel==0x37 && allocated ? query_error : 0;
            if (full && full_error_selector==sel) err=-50;
            if (sel==0x39) assert(guest_read32(sp+2)==0xffffffff);
            if (sel==0x37 || sel==0x39) {
                if (allocated) {
                    assert(psn==allocation_ptr+(full ? 16 : 0));
                    if (full) {
                        for(unsigned i=0;i<240;i+=4) assert(guest_read32(allocation_ptr+i)==0xa5a5a5a5);
                    } else for(unsigned i=0;i<24;i+=4) assert(guest_read32(psn+i)==0xa5a5a5a5);
                }
                if (!allocated || !psn_unwritten) {
                    guest_write32(psn,0);
                    if (!allocated || !psn_half_written) guest_write32(psn+4,sel==0x39 ? front_psn : 100);
                }
                if(allocated && psn_guard_bad) guest_write32(psn+8,0);
            }
            else if (sel==0x38) {
                uint32 low=guest_read32(psn+4);
                assert(guest_read32(psn)==0);
                if (full) {
                    if (full_duplicate) low=100;
                    else if (!low) low=full_missing_current ? 101 : 100;
                    else if (low<100+full_count-1) ++low;
                    else { if (!full_bad_end) low=0; err=-600; }
                } else if (low==0) low=100; else if (low==100) low=200;
                else { assert(low==200); low=0; err=-600; }
                guest_write32(psn+4,low);
            } else {
                uint32 info=guest_read32(sp+2); assert(info==r->a[1]);
                assert(guest_read32(info)==60);
                Process p=process(guest_read32(psn+4));
                uint32 name=guest_read32(info+4), spec=guest_read32(info+56);
                if (full) {
                    assert(psn==allocation_ptr+16 && info==allocation_ptr+32);
                    assert(name==allocation_ptr+96 && spec==allocation_ptr+144);
                    guest_range(info,60); guest_range(name,32); guest_range(spec,70);
                }
                guest_write32(info+8,p.psn.high); guest_write32(info+12,p.psn.low);
                guest_write32(info+16,p.type); guest_write32(info+20,p.signature);
                guest_write32(info+48,p.launch_date);
                pstr(name,p.name); guest_write16(spec,p.volume); guest_write32(spec+2,p.parent_id); pstr(spec+6,p.file_name);
                if (corrupt_info) guest_write32(info+12,999);
                if (corrupt_guard) MOCK_RAM[guest_addr(spec+70)]=0;
                if (full) {
                    switch (bad_info_field) {
                    case 1: guest_write32(info,64); break;
                    case 2: guest_write32(info+4,name+4); break;
                    case 3: guest_write32(info+56,spec+4); break;
                    case 4: guest_write32(info+12,999); break;
                    case 5: MOCK_RAM[guest_addr(name)]=32; break;
                    case 6: MOCK_RAM[guest_addr(spec+6)]=64; break;
                    case 7: MOCK_RAM[guest_addr(name)]=0; break;
                    case 8: MOCK_RAM[guest_addr(spec+6)]=0; break;
                    case 9: guest_write32(info+20,0xa5a5a5a5); break;
                    case 10: guest_write32(psn+4,999); break;
                    case 11: guest_write32(info+48,0xa5a5a5a5); break;
                    case 12: guest_write16(spec,0xa5a5); break;
                    case 13: guest_write32(info+16,0); break;
                    case 14: guest_write32(info+20,0); break;
                    default: break;
                    }
                }
            }
            if (full && bad_guard_byte>=0) MOCK_RAM[guest_addr(allocation_ptr+bad_guard_byte)]=0;
            if (full && full_post_error) guest_write16(0xaf0,2);
            sp+=2+4*args;
            if (!leave_result) guest_write16(sp,static_cast<uint16>(err));
            break;
        }
        default: assert(!"unexpected thunk instruction");
        }
    }
    assert(!"thunk failed to return");
}

int main() {
    std::vector<uint8> ram(RAMSize); MOCK_RAM=ram.data();
    { Fake f; auto r=collect(f); assert(r.complete && r.processes.size()==2 && r.next_calls==3 && r.info_calls==2);
      assert(r.ticks_end>r.ticks_begin); std::cout << serialize(r,"test-nonce",1) << '\n'; }
    { Fake f; f.current_error=-50; auto r=collect(f); assert(!r.complete && f.calls==0); }
    { Fake f; f.front_error=-50; auto r=collect(f); assert(!r.complete && f.calls==0); }
    { Fake f; f.next_error=-50; assert(!collect(f).complete); }
    { Fake f; f.info_error=-50; assert(!collect(f).complete); }
    { Fake f; f.invalid=true; assert(!collect(f).complete); }
    { Fake f; f.mismatched=true; assert(!collect(f).complete); }
    { Fake f; f.duplicate=true; auto r=collect(f); assert(!r.complete && r.next_calls==2); }
    { Fake f; f.nonnil_end=true; assert(!collect(f).complete); }
    { Fake f; f.noncanonical=true; assert(!collect(f).complete); }
    { Fake f; f.entries.clear(); auto r=collect(f); assert(!r.complete && r.next_calls==1); }
    { Fake f; f.entries={process(200)}; assert(!collect(f).complete); }
    for (unsigned n : {64u,65u}) {
        Fake f; f.entries.clear(); for (unsigned i=0;i<n;++i) f.entries.push_back(process(100+i));
        auto r=collect(f); assert(r.complete==(n==64)); assert(r.processes.size()==64 && r.next_calls==65);
    }
    assert(thunk(0x36).empty() && thunk(0x3b).empty()); // never SetFrontProcess
    for (uint16_t sel=0x37; sel<=0x3a; ++sel) {
        auto b=thunk(sel); std::cout << "THUNK " << hex(sel) << ' ';
        for (auto x:b) { std::printf("%02x",x); }
        std::cout << '\n';
    }
    WriteMacInt32(XLM_RUN_MODE,MODE_EMUL_OP); setenv("NS_UI_PROCESS_CENSUS","1",1);
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_PSN");
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_FULL");
    auto no_guest_work=[&](const char *nonce,const char *reason) {
        const unsigned e=execute_calls, q=trap_calls, a=alloc_calls, d=dispose_calls;
        const unsigned s=scratch_allocations; const uint32 proc=proc_top;
        auto result=guest_census(nonce);
        assert(result.find("\"status\":\"UNAVAILABLE\"")!=std::string::npos);
        assert(result.find("\"complete\":false")!=std::string::npos && result.find(reason)!=std::string::npos);
        // Count every nested call, including a future RTS prelude/export, and
        // both host scratch/proc and guest Memory Manager allocations. Merely
        // checking the final scratch pointer would miss allocate-then-free.
        assert(execute_calls==e && trap_calls==q && alloc_calls==a && dispose_calls==d);
        assert(scratch_allocations==s && proc_top==proc && !allocated);
        return result;
    };
    auto j=no_guest_work("bare-gate","guest-mode-required");
    std::cout << "BARE-RESULT " << j << '\n';
    for (auto value : {"0", "true", "01"}) {
        setenv("NS_UI_PROCESS_CENSUS_GUEST_PSN",value,1);
        setenv("NS_UI_PROCESS_CENSUS_GUEST_FULL",value,1);
        no_guest_work("invalid-modes","guest-mode-required");
    }
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_FULL");
    setenv("NS_UI_PROCESS_CENSUS_GUEST_PSN","1",1);
    unsigned query_before=trap_calls;
    j=guest_census("guest-owned");
    assert(j.find("guest-psn-current-only")!=std::string::npos && j.find("\"complete\":false")!=std::string::npos);
    assert(j.find("\"current\":{\"err\":0,\"psn\":[0,100]}")!=std::string::npos);
    assert(trap_calls==query_before+1 && alloc_calls==1 && dispose_calls==1 && !allocated);
    { GuestAPI api; PSN p; Process out; bool valid=true; unsigned before=trap_calls;
      assert(api.front(p)==unattempted && api.next(p)==unattempted && api.info(p,out,valid)==unattempted);
      assert(!valid && trap_calls==before); }
    alloc_memerr=-108; allocation_ptr=0; query_before=trap_calls;
    j=guest_census("alloc-failed"); assert(j.find("guest-psn-allocation-refused")!=std::string::npos);
    assert(trap_calls==query_before && dispose_calls==1); alloc_memerr=0;
    alloc_memerr=-108; allocation_ptr=0x60000;
    j=guest_census("alloc-contradictory"); assert(j.find("guest-psn-allocation-refused")!=std::string::npos);
    assert(trap_calls==query_before && dispose_calls==1); alloc_memerr=0;
    allocation_ptr=0x60001;
    j=guest_census("alloc-malformed"); assert(j.find("guest-psn-allocation-refused")!=std::string::npos);
    assert(trap_calls==query_before && dispose_calls==1); allocation_ptr=0x60000;
    psn_guard_bad=true; j=guest_census("guest-guard"); psn_guard_bad=false;
    assert(j.find("guest-psn-guard-mismatch")!=std::string::npos && dispose_calls==2 && !allocated);
    for(bool half : {false,true}) {
        psn_unwritten=!half; psn_half_written=half;
        j=guest_census("guest-unwritten"); assert(j.find("guest-psn-query-unavailable")!=std::string::npos);
        psn_unwritten=psn_half_written=false;
    }
    leave_result=true; j=guest_census("guest-no-result"); leave_result=false;
    assert(j.find("guest-psn-api-error")!=std::string::npos && j.find("\"current\":{\"err\":null")!=std::string::npos);
    query_error=-50; j=guest_census("guest-api-error"); query_error=0;
    assert(j.find("guest-psn-api-error")!=std::string::npos && j.find("\"current\":{\"err\":-50")!=std::string::npos && !allocated);
    dispose_memerr=-110; j=guest_census("guest-dispose-error"); dispose_memerr=0;
    assert(j.find("guest-psn-disposal-refused")!=std::string::npos && !allocated);
    for(auto tag : {"GUEST-QUERY","GUEST-ALLOC","GUEST-DISPOSE"}) {
        auto b=std::strcmp(tag,"GUEST-QUERY")==0 ? guest_psn_thunk() : guest_memory_thunk(std::strcmp(tag,"GUEST-ALLOC")==0);
        std::cout<<tag<<' '; for(auto x:b) std::printf("%02x",x); std::cout<<'\n';
    }
    setenv("NS_UI_PROCESS_CENSUS_GUEST_FULL","1",1);
    unsigned before=trap_calls, alloc_before=alloc_calls;
    no_guest_work("conflict","conflicting-guest-modes");
    assert(trap_calls==before && alloc_calls==alloc_before);
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_PSN");
    before=trap_calls; unsigned disposed=dispose_calls;
    front_psn=101; // independent current/front positive controls in the real adapter
    j=guest_census("full-owned");
    assert(j.find("\"complete\":true")!=std::string::npos && !allocated);
    assert(j.find("\"exportChunks\":70")!=std::string::npos && trap_calls==before+7);
    assert(alloc_calls==alloc_before+1 && dispose_calls==disposed+1);
    std::cout << "FULL-RESULT " << j << '\n';
    for(uint16 sel=0x37;sel<=0x3a;++sel) {
        auto b=guest_full_query_thunk(sel); std::cout << "FULL-THUNK " << hex(sel) << ' ';
        for(auto x:b) { std::printf("%02x",x); }
        std::cout << '\n';
    }
    std::cout << "FULL-EXPORT ";
    for(auto x:guest_full_export_thunk()) { std::printf("%02x",x); }
    std::cout << '\n';
    auto refused=[&](const char *nonce,const char *reason) {
        unsigned d=dispose_calls, a=alloc_calls;
        auto result=guest_census(nonce);
        assert(result.find(reason)!=std::string::npos && result.find("\"complete\":false")!=std::string::npos);
        assert(!allocated && alloc_calls==a+1 && dispose_calls==d+1);
    };
    for(int byte : {0,15,24,31,92,95,128,143,214,239}) {
        bad_guard_byte=byte; refused("full-guard","guest-full-guard-mismatch");
    }
    bad_guard_byte=-1;
    for(int chunk=0;chunk<10;++chunk) {
        export_fail_chunk=chunk; refused("full-export","guest-full-export-refused");
    }
    export_fail_chunk=-1;
    for(int reg=1;reg<=6;++reg) {
        export_drop_register=reg; refused("full-export-register","guest-full-export-refused");
    }
    export_drop_register=0;
    full_bad_a2=true; refused("full-a2","guest-full-register-mismatch"); full_bad_a2=false;
    allocation_ptr=0x20060000;
    j=guest_census("full-nonidentity");
    assert(j.find("\"complete\":true")!=std::string::npos && !allocated);
    assert(j.find("\"ptrHex\":\"20060000\"")!=std::string::npos);
    allocation_ptr=0x60000;
    for(int field=1;field<=14;++field) {
        if (field == 7 || field == 8) continue;
        bad_info_field=field; refused("full-info","guest-full-invalid-info");
    }
    for(int field : {7, 8}) {
        bad_info_field=field;
        j=guest_census("full-empty-name");
        assert(j.find("\"complete\":true")!=std::string::npos && !allocated);
    }
    bad_info_field=0;
    for(int sel=0x37;sel<=0x3a;++sel) {
        full_error_selector=sel; refused("full-api",sel==0x37 ? "current-unavailable" : sel==0x39 ? "front-unavailable" : sel==0x38 ? "next-error" : "info-error");
    }
    full_error_selector=0;
    leave_result=true; refused("full-no-result","current-unavailable"); leave_result=false;
    psn_unwritten=true; refused("full-unwritten","guest-full-psn-unwritten"); psn_unwritten=false;
    psn_half_written=true; refused("full-half","guest-full-psn-unwritten"); psn_half_written=false;
    full_duplicate=true; refused("full-duplicate","duplicate-psn"); full_duplicate=false;
    full_bad_end=true; refused("full-bad-end","next-error"); full_bad_end=false;
    full_missing_current=true; refused("full-control","missing-positive-control"); full_missing_current=false;
    full_count=1; // current=100 remains enumerated; only front=101 is missing
    refused("full-missing-front","missing-positive-control"); full_count=2;
    dispose_memerr=-110; refused("full-dispose","guest-full-disposal-refused"); dispose_memerr=0;
    full_post_error=true; refused("full-af0","guest-full-error-after"); full_post_error=false;
    before=alloc_calls; j=guest_census("full-af0-before");
    assert(j.find("guest-full-error-before")!=std::string::npos && alloc_calls==before);
    WriteMacInt16(0xaf0,0);
    for (unsigned count : {64u,65u}) {
        full_count=count; j=guest_census("full-bound");
        assert(j.find(count==64 ? "\"complete\":true" : "process-limit")!=std::string::npos);
        assert(j.find("\"queryCalls\":131")!=std::string::npos);
        assert(j.find("\"exportChunks\":1310")!=std::string::npos && !allocated);
    }
    full_count=2;
    for(uint32 ptr : {0u,0x60001u,0xfffffff0u}) {
        allocation_ptr=ptr; before=trap_calls; disposed=dispose_calls;
        j=guest_census("full-alloc-bad");
        assert(j.find("guest-full-allocation-refused")!=std::string::npos);
        assert(trap_calls==before && dispose_calls==disposed && !allocated);
    }
    allocation_ptr=0x60000;
    alloc_memerr=-108; before=trap_calls; disposed=dispose_calls;
    j=guest_census("full-alloc-error"); alloc_memerr=0;
    assert(j.find("guest-full-allocation-refused")!=std::string::npos && trap_calls==before && dispose_calls==disposed);
    front_psn=100; // retain the explicit full mode to exercise the seam refusal
    before=trap_calls;
    unsetenv("NS_UI_PROCESS_CENSUS"); no_guest_work("off","disabled");
    setenv("NS_UI_PROCESS_CENSUS","1",1); WriteMacInt32(XLM_RUN_MODE,MODE_NATIVE);
    no_guest_work("mode","not-emul-op");
    assert(trap_calls==before);
    assert(diag_kinds.empty() && rts_controls==0); // default-off emits no reentry experiment
    WriteMacInt32(XLM_RUN_MODE,MODE_EMUL_OP);
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_FULL");
    setenv("NS_UI_PROCESS_CENSUS_ENTRY_DIAG","1",1);
    no_guest_work("entry-bare","guest-mode-required");
    for (auto value : {"0", "true", "01"}) {
        setenv("NS_UI_PROCESS_CENSUS_GUEST_PSN",value,1);
        setenv("NS_UI_PROCESS_CENSUS_GUEST_FULL",value,1);
        no_guest_work("entry-invalid-modes","guest-mode-required");
    }
    assert(diag_kinds.empty() && rts_controls==0);
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_FULL");
    setenv("NS_UI_PROCESS_CENSUS_GUEST_PSN","1",1);
    diag_kinds.clear(); before=trap_calls;
    unsigned allocated_before=alloc_calls, disposed_before=dispose_calls;
    j=guest_census("entry-guest-owned");
    assert(j.find("guest-psn-current-only")!=std::string::npos && j.find("\"complete\":false")!=std::string::npos);
    assert((diag_kinds==std::vector<unsigned>{0,1}) && rts_controls==1 && trap_calls==before+1);
    assert(alloc_calls==allocated_before+1 && dispose_calls==disposed_before+1 && !allocated);
    assert(diag_size==48 && diag_scratch==allocation_ptr && diag_span==24);
    const auto actual_query=guest_psn_thunk();
    assert(!std::memcmp(MOCK_RAM+diag_code,actual_query.data(),actual_query.size()));
    before=trap_calls; allocated_before=alloc_calls; disposed_before=dispose_calls;
    diag_refuse_query=true;
    j=guest_census("entry-query-refused"); diag_refuse_query=false;
    assert(j.find("guest-psn-query-refused")!=std::string::npos);
    assert(trap_calls==before && alloc_calls==allocated_before+1 && dispose_calls==disposed_before+1 && !allocated);
    diag_authenticate_query=false; disposed_before=dispose_calls;
    j=guest_census("entry-query-unauthenticated"); diag_authenticate_query=true;
    assert(j.find("guest-psn-query-unauthenticated")!=std::string::npos);
    assert(trap_calls==before+1 && dispose_calls==disposed_before+1 && !allocated);
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_PSN");
    setenv("NS_UI_PROCESS_CENSUS_GUEST_FULL","1",1);
    diag_kinds.clear(); diag_selectors.clear(); before=trap_calls;
    j=guest_census("entry-full");
    assert(j.find("\"complete\":true")!=std::string::npos && trap_calls==before+7);
    assert((diag_selectors==std::vector<unsigned>{0,0x37,0x39,0x38,0x3a,0x38,0x3a,0x38}));
    assert(diag_scratch==allocation_ptr && diag_span==240 && !allocated);
    for(unsigned selector : {0x37u,0x38u,0x39u,0x3au}) {
        diag_refuse_selector=selector; disposed_before=dispose_calls;
        j=guest_census("entry-full-refused");
        assert(j.find("guest-full-entry-refused")!=std::string::npos && j.find("\"complete\":false")!=std::string::npos);
        assert(dispose_calls==disposed_before+1 && !allocated);
        diag_refuse_selector=0; diag_unauthenticated_selector=selector; disposed_before=dispose_calls;
        j=guest_census("entry-full-unauthenticated");
        assert(j.find("guest-full-query-unauthenticated")!=std::string::npos && j.find("\"complete\":false")!=std::string::npos);
        assert(dispose_calls==disposed_before+1 && !allocated);
        diag_unauthenticated_selector=0;
    }
    // Mode conflict must refuse before even the RTS control or allocation.
    setenv("NS_UI_PROCESS_CENSUS_GUEST_PSN","1",1);
    unsigned controls_before=rts_controls; allocated_before=alloc_calls;
    no_guest_work("entry-full-conflict","conflicting-guest-modes");
    assert(rts_controls==controls_before && alloc_calls==allocated_before);
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_PSN");
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_FULL");
    setenv("NS_UI_PROCESS_CENSUS_GUEST_PSN","1",1);
    before=trap_calls; diag_kinds.clear(); diag_authenticate=false;
    j=guest_census("bad-rts");
    assert(j.find("entry-diagnostic-rts-unavailable")!=std::string::npos);
    assert((diag_kinds==std::vector<unsigned>{0}) && trap_calls==before);
    diag_kinds.clear(); diag_refuse=true;
    controls_before=rts_controls;
    j=guest_census("unreadable-code");
    assert(j.find("entry-diagnostic-rts-unavailable")!=std::string::npos);
    assert(trap_calls==before && rts_controls==controls_before);
    unsetenv("NS_UI_PROCESS_CENSUS_ENTRY_DIAG");
    // The same low-memory sentinel used by deeper nested calls is not an
    // ownership witness for this call. Wrong PC and unmatched entry also fail.
    NSProcessCensusEntryDiagState state;
    state.active=true; state.code=0x50580000;
    assert(!state.enter(0x50581000,1));
    assert(state.enter(0x50580000,1));
    assert(!state.enter(0x50580000,2));
    state.observe_return(0x284c,3); assert(!state.sentinel);
    state.observe_return(0x1234,2); assert(!state.sentinel);
    state.observe_return(0x284c,2); assert(state.sentinel && !state.complete());
    state.returned=true; assert(state.complete());
    // A successful handler return is stronger than an attempted RTS load.
    NSProcessCensusRTSControl control; control.sp=0x1000;
    control.after(0x680a73a8,0x83010000,0x680a73ac,0x1000,0x284c,true);
    assert(!control.complete()); // no matching pre-instruction
    control.before(0x680a73a8,0x83010000,0x1000,false);
    control.after(0x680a73a8,0x83010000,0x680a73ac,0x1000,0x284c,false);
    assert(!control.complete()); // descendant cannot certify owner
    control.before(0x680a73a8,0x83010000,0x1004,true);
    control.after(0x680a73a8,0x83010000,0x680a73ac,0x1004,0x284c,true);
    assert(!control.complete()); // wrong A7
    control.before(0x680a73a8,0x83010000,0x1000,true);
    control.after(0x680a73a8,0x83010000,0x68067da0,0x1000,0x284c,true);
    assert(!control.complete()); // tail sample is not the load successor
    control.before(0x680a73a8,0x83010000,0x1000,true);
    control.after(0x680a73a8,0x83010000,0x680a73ac,0x1000,0x7fffdead,true);
    assert(!control.complete()); // wrong produced value
    control.before(0x680a73a8,0x83010000,0x1000,true);
    control.after(0x680a73a8,0x83010000,0x680a73ac,0x1000,0x284c,true);
    assert(control.complete());
    control.escaped=true; assert(!control.complete());

    uint32_t gr[32]={}, ea=0; unsigned width=0;
    gr[27]=0xaf0;
    assert(ns_process_census_scalar_store(0xb09b0000,gr,ea,width));
    assert(ea==0xaf0 && width==2); // decompressed ROM's actual AF0 writer
    gr[1]=0x1000;
    assert(ns_process_census_scalar_store(0x9481fffc,gr,ea,width));
    assert(ea==0xffc && width==4); // signed D-form displacement / update
    gr[0]=0x12345678;
    assert(ns_process_census_scalar_store(0xb0800af0,gr,ea,width));
    assert(ea==0xaf0 && width==2); // RA=0 means zero, not r0
    gr[6]=0x100; gr[7]=0x9f0;
    assert(ns_process_census_scalar_store((31u<<26)|(4u<<21)|(6u<<16)|(7u<<11)|(407u<<1),gr,ea,width));
    assert(ea==0xaf0 && width==2); // indexed sthx
    gr[1]=0xffffffff;
    assert(!ns_process_census_scalar_store(0x90810000,gr,ea,width)); // overflowing span
    assert(!ns_process_census_scalar_store(0x83010000,gr,ea,width)); // load
    assert(!ns_process_census_scalar_store(0xd8010000,gr,ea,width)); // FP store outside scope
    // Execute the production foreground adapter against the same independent
    // 68k/guest-buffer double. No process enumeration or forged front switch.
    WriteMacInt16(0xaf0, 0);
    front_psn = 100;
    unsigned serialized = 0;
    auto foreground_serializer = [&]() { ++serialized; return std::string("{\"nonce\":\"owner\"}"); };
    auto foreground = guest_foreground_snapshot(foreground_serializer);
    assert(foreground.state == ns_ui_foreground::State::qualified && serialized == 1 && !allocated);
    assert(foreground.buffer.query_calls == 5 && foreground.buffer.export_chunks == 50);
    std::cout << "FOREGROUND-RESULT " << ns_ui_foreground::evidence(foreground, "owner") << '\n';
    front_psn = 101;
    before = trap_calls; disposed = dispose_calls;
    foreground = guest_foreground_snapshot(foreground_serializer);
    assert(foreground.state == ns_ui_foreground::State::defer && serialized == 1);
    assert(trap_calls == before + 2 && dispose_calls == disposed + 1 && !allocated);
    front_psn = 100;
    foreground = guest_foreground_snapshot([&]() {
        front_psn = 101; return std::string("{\"nonce\":\"changed\"}");
    });
    assert(foreground.state == ns_ui_foreground::State::defer && foreground.snapshot.empty() && !allocated);
    front_psn = 100;
    for (unsigned fault = 0; fault < 5; ++fault) {
        bad_guard_byte = fault == 0 ? 0 : -1;
        dispose_memerr = fault == 1 ? -110 : 0;
        full_error_selector = fault == 2 ? 0x37 : 0;
        full_bad_a2 = fault == 3;
        bad_info_field = fault == 4 ? 1 : 0;
        disposed = dispose_calls;
        foreground = guest_foreground_snapshot(foreground_serializer);
        assert(foreground.state == ns_ui_foreground::State::unavailable);
        assert(foreground.snapshot.empty() && dispose_calls == disposed + 1 && !allocated);
    }
    bad_guard_byte = -1; dispose_memerr = 0; full_error_selector = 0;
    full_bad_a2 = false; bad_info_field = 0;
    WriteMacInt16(0xaf0, 2); before = trap_calls; disposed = dispose_calls;
    foreground = guest_foreground_snapshot(foreground_serializer);
    assert(foreground.state == ns_ui_foreground::State::unavailable &&
           before == trap_calls && disposed == dispose_calls && !allocated);
    // 0xFFFF in DSErrCode ($AF0) is ROM initialization, not an active error: both
    // guest_census (full mode) and guest_foreground_snapshot must succeed cleanly with it.
    unsetenv("NS_UI_PROCESS_CENSUS_GUEST_PSN");
    setenv("NS_UI_PROCESS_CENSUS_GUEST_FULL", "1", 1);
    unsigned dserr_before_reads = dserr_read_checks;
    WriteMacInt16(0xaf0, 0xffff);
    j = guest_census("full-af0-ffff");
    assert(j.find("\"complete\":true") != std::string::npos &&
           j.find("\"dserrBefore\":65535") != std::string::npos &&
           j.find("\"dserrAfter\":65535") != std::string::npos &&
           dserr_read_checks == dserr_before_reads + 2 && !allocated);
    foreground = guest_foreground_snapshot(foreground_serializer);
    assert(foreground.state == ns_ui_foreground::State::qualified &&
           foreground.buffer.dserr_before_readable && foreground.buffer.dserr_before == 0xffffu &&
           foreground.buffer.dserr_after_readable && foreground.buffer.dserr_after == 0xffffu &&
           !allocated);

    // #3609: Unreadable DSErrCode before allocation (VM-aware read returns nullptr).
    // Leave 0x1234 in flat MOCK_RAM[$AF0] to prove flat ReadMacInt16 is never consulted.
    WriteMacInt16(0xaf0, 0x1234);
    dserr_deny_mode = 1;
    before = alloc_calls; unsigned traps_before = trap_calls; disposed = dispose_calls;
    j = guest_census("full-af0-unreadable-before");
    assert(j.find("\"complete\":false") != std::string::npos &&
           j.find("\"reason\":\"guest-full-dserr-unreadable-before\"") != std::string::npos &&
           j.find("\"dserrBefore\":null") != std::string::npos &&
           j.find("\"dserrAfter\":null") != std::string::npos &&
           alloc_calls == before && trap_calls == traps_before && dispose_calls == disposed && !allocated);
    std::cout << "UNREADABLE-BEFORE " << j << '\n';
    foreground = guest_foreground_snapshot(foreground_serializer);
    assert(foreground.state == ns_ui_foreground::State::unavailable &&
           std::strcmp(foreground.reason, "guest-full-dserr-unreadable-before") == 0 &&
           !foreground.buffer.dserr_before_readable && !foreground.buffer.dserr_after_readable &&
           alloc_calls == before && !allocated);

    // Unreadable DSErrCode during finish() with clean 0 before: disposal still executes
    // and completes; result rejects with guest-full-dserr-unreadable-after and dserrAfter:null.
    WriteMacInt16(0xaf0, 0);
    dserr_read_checks = 0; dserr_deny_mode = 2;
    before = alloc_calls; disposed = dispose_calls;
    j = guest_census("full-af0-unreadable-after");
    assert(j.find("\"complete\":false") != std::string::npos &&
           j.find("\"reason\":\"guest-full-dserr-unreadable-after\"") != std::string::npos &&
           j.find("\"disposalAttempted\":true") != std::string::npos &&
           j.find("\"disposalReturned\":true") != std::string::npos &&
           j.find("\"dserrBefore\":0") != std::string::npos &&
           j.find("\"dserrAfter\":null") != std::string::npos &&
           alloc_calls == before + 1 && dispose_calls == disposed + 1 && !allocated);
    std::cout << "UNREADABLE-AFTER " << j << '\n';
    dserr_read_checks = 0; dserr_deny_mode = 2;
    foreground = guest_foreground_snapshot(foreground_serializer);
    assert(foreground.state == ns_ui_foreground::State::unavailable &&
           std::strcmp(foreground.reason, "guest-full-dserr-unreadable-after") == 0 &&
           foreground.buffer.disposal_returned && foreground.buffer.dserr_before_readable &&
           !foreground.buffer.dserr_after_readable && !allocated);

    // Unreadable DSErrCode during finish() preserves an earlier failure outcome and disposal:
    // (a) error-before + unreadable-after -> keeps guest-full-error-before
    WriteMacInt16(0xaf0, 2);
    dserr_read_checks = 0; dserr_deny_mode = 2;
    j = guest_census("full-first-fail-err-before");
    assert(j.find("\"reason\":\"guest-full-error-before\"") != std::string::npos &&
           j.find("\"dserrBefore\":2") != std::string::npos &&
           j.find("\"dserrAfter\":null") != std::string::npos && !allocated);
    // (b) unreadable-before + guest error after -> keeps guest-full-dserr-unreadable-before
    WriteMacInt16(0xaf0, 2);
    dserr_read_checks = 0; dserr_deny_mode = 3;
    j = guest_census("full-first-fail-unreadable-before");
    assert(j.find("\"reason\":\"guest-full-dserr-unreadable-before\"") != std::string::npos &&
           j.find("\"dserrBefore\":null") != std::string::npos &&
           j.find("\"dserrAfter\":2") != std::string::npos && !allocated);
    // (c) guard mismatch + unreadable-after -> disposal preserved, keeps guest-full-guard-mismatch
    WriteMacInt16(0xaf0, 0xffff);
    bad_guard_byte = 0; dserr_read_checks = 0; dserr_deny_mode = 2;
    disposed = dispose_calls;
    j = guest_census("full-first-fail-guard");
    bad_guard_byte = -1;
    assert(j.find("\"reason\":\"guest-full-guard-mismatch\"") != std::string::npos &&
           j.find("\"dserrBefore\":65535") != std::string::npos &&
           j.find("\"dserrAfter\":null") != std::string::npos &&
           dispose_calls == disposed + 1 && !allocated);
    // (d) disposal refused + unreadable-after -> disposal attempted/returned, keeps guest-full-disposal-refused
    dispose_memerr = -110; dserr_read_checks = 0; dserr_deny_mode = 2;
    disposed = dispose_calls;
    j = guest_census("full-first-fail-dispose");
    dispose_memerr = 0;
    assert(j.find("\"reason\":\"guest-full-disposal-refused\"") != std::string::npos &&
           j.find("\"disposalReturned\":true") != std::string::npos &&
           j.find("\"disposalErr\":-110") != std::string::npos &&
           j.find("\"dserrAfter\":null") != std::string::npos &&
           dispose_calls == disposed + 1 && !allocated);

    dserr_deny_mode = 0;
    WriteMacInt16(0xaf0, 0);
    std::cout << "process_census: ALL OK (offline fake traps only)\n";
}
