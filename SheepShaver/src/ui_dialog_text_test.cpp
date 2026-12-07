// Offline contract/ABI tests, not evidence of a returning VM-on guest trap.
#include "cpu_emulation.h" // uitest flat-memory adapter
#include <cassert>
#include <stdexcept>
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
extern "C" uint8_t *ns_hle_guest_span_access(int, uint32_t a, uint32_t n, int) { return uint64_t(a)+n<=RAMSize?MOCK_RAM+a:nullptr; }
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
    assert(uint64_t(a)+n<=0x100000); return a;
}
static uint32 guest_read32(uint32 a) { return ReadMacInt32(guest_addr(a,4)); }
static uint16 guest_read16(uint32 a) { return ReadMacInt16(guest_addr(a,2)); }
static void guest_write32(uint32 a,uint32 v) { WriteMacInt32(guest_addr(a,4),v); }
static void guest_write16(uint32 a,uint16 v) { WriteMacInt16(guest_addr(a,2),v); }
static void pstr(uint32 a, const std::string &s) {
    MOCK_RAM[guest_addr(a)]=s.size(); Host2Mac_memcpy(guest_addr(a+1,s.size()),s.data(),s.size());
}
static std::string question="Save changes to \"NewSheep Filter Bench.tif\" before closing?";
static bool actual_split=false, throw_text=false, throw_cleanup=false; static unsigned last_item=0;
static std::string split_prefix="Save changes to the Adobe Photoshop document";
static std::string split_operand=std::string(1,char(0xd2))+"NewSheep Filter Bench.tif"+char(0xd3)+" before closing?";
static int split_rect_mode=0;
static std::string actual_text(unsigned index) { return index==6?split_prefix:split_operand; }
static unsigned dialog_fault=0, item_calls=0, text_calls=0, size_calls=0;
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
    for (unsigned steps=0; steps<1024; ++steps) {
        uint16 op=guest_read16(pc); pc+=2;
        switch (op) {
        case 0x7200: r->d[1]=0; break;
        case 0x323c: r->d[1]=(r->d[1]&0xffff0000)|guest_read16(pc);pc+=2;break;
        case 0x2f02: push32(r->d[2]);break;
        case 0x3f03: push16(r->d[3]);break;
        case 0x357c: {uint16 v=guest_read16(pc);pc+=2;uint32 a=r->a[2]+int16(guest_read16(pc));pc+=2;guest_range(a,2);guest_write16(a,v);break;}
        case 0x257c: {uint32 v=guest_read32(pc);pc+=4;uint32 a=r->a[2]+int16(guest_read16(pc));pc+=2;guest_range(a,4);guest_write32(a,v);break;}
        case 0x41e8: case 0x43e8: r->a[(op>>9)&7]=r->a[0]+int16(guest_read16(pc));pc+=2;break;
        case 0x22fc: guest_range(r->a[1],4);guest_write32(r->a[1],guest_read32(pc));pc+=4;r->a[1]+=4;break;
        case 0xa98d: {
            ++item_calls;
            uint32 rect=guest_read32(sp), handle=guest_read32(sp+4), type=guest_read32(sp+8);
            assert(rect==allocation_ptr+536 && handle==allocation_ptr+532 && type==allocation_ptr+528);
            assert(guest_read16(sp+12)>=1 && guest_read32(sp+14)==0x4000);
            last_item=guest_read16(sp+12);
            guest_write16(type,dialog_fault==1?0:(actual_split?136:8));guest_write32(handle,dialog_fault==2&&item_calls%2==0?0x5020:(actual_split&&last_item==7?0x5010:0x5000));
            for(unsigned i=0;i<4;++i)guest_write16(rect+i*2,i<2?10:(i==2?30:200));
            if(actual_split) {int vals[4]={last_item==6?9:25,57,last_item==6?25:41,last_item==6?366:333};
                if(last_item==7 && (split_rect_mode==1 || split_rect_mode==2)) {int delta=split_rect_mode==1?1:-1;vals[0]+=delta;vals[2]+=delta;}
                if(split_rect_mode==3) {int delta=last_item==6?16:-16;vals[0]+=delta;vals[2]+=delta;}
                for(unsigned i=0;i<4;++i)guest_write16(rect+i*2,vals[i]);}
            sp+=18; r->d[0]=0xBAD0BAD0;break; // VOID API: D0 deliberately meaningless
        }
        case 0xa025: ++size_calls;assert(r->a[0]==0x5000 || r->a[0]==0x5010);r->d[0]=dialog_fault==3?255:(actual_split?actual_text(last_item).size():question.size());guest_write16(0x220,dialog_fault==4?-109:0);break;
        case 0xa990: {
            ++text_calls;if(throw_text)throw std::runtime_error("primary-host-observer-failure");uint32 output=guest_read32(sp);assert(output==allocation_ptr+256 && (guest_read32(sp+4)==0x5000 || guest_read32(sp+4)==0x5010));
            guest_range(output,256);pstr(output,actual_split?actual_text(last_item):question);
            if(dialog_fault==5)MOCK_RAM[guest_addr(allocation_ptr+512)]=0;
            if(dialog_fault==6)WriteMacInt32(0x9d6,0x4010);
            if(dialog_fault==7)WriteMacInt16(0xaf0,2);
            if(dialog_fault==8)MOCK_RAM[guest_addr(output)]=255;
            sp+=8;r->d[0]=0xBAD0BAD0;break;
        }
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
            ++alloc_calls; assert((r->d[0]==24 || r->d[0]==240 || r->d[0]==576) && !allocated && r->a[0]==0);
            allocation_size=r->d[0];
            r->a[0]=allocation_ptr; allocated=!alloc_memerr && allocation_ptr && !(allocation_ptr&3) &&
                uint64_t(allocation_ptr)+allocation_size<=UINT64_C(0x100000000);
            r->d[0]=0x12345678; // D0 is deliberately NOT the Memory Manager status.
            guest_write16(0x0220,static_cast<uint16>(alloc_memerr)); break;
        case 0xa01f:
            ++dispose_calls; assert(allocated && r->a[0]==allocation_ptr); if(throw_cleanup)throw std::runtime_error("secondary-cleanup-failure");
            allocated=false; r->d[0]=0x87654321;
            guest_write16(0x0220,static_cast<uint16>(dispose_memerr)); break;
        case 0x70ff: r->d[0]=0xffffffff; break;
        case 0x2f00: push32(r->d[0]); break;
        case 0x301f: r->d[0]=(r->d[0]&0xffff0000)|guest_read16(sp); sp+=2; break;
        case 0x4e75:
            assert(sp==0x70000 && r->a[2]==original_a2);
            if (exporting && export_drop_register) r->d[export_drop_register]=0xdeadbeefu;
            if (!exporting && allocated && allocation_size>=240 && full_bad_a2) r->a[2]=1;
            return;
        case 0xa88f: {
            ++trap_calls; export_inquery=0;
            const bool full=allocated && allocation_size>=240;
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
    static std::array<uint8_t,0x100000> ram{};MOCK_RAM=ram.data();
    auto reset=[] {dialog_fault=0;item_calls=text_calls=size_calls=0;WriteMacInt32(0x9d6,0x4000);WriteMacInt16(0x406c,2);MOCK_RAM[0x406e]=MOCK_RAM[0x406f]=1;WriteMacInt16(0xaf0,0);};
    auto run=[] (const std::vector<unsigned> &indices) {ns_ui_dialog_text::GuestAPI api(0x4000);return ns_ui_dialog_text::capture(api,0x4000,indices);};
    reset();auto good=run({5});assert(good.complete && good.texts.size()==1 && !allocated);
    assert(good.buffer.size==576 && good.buffer.query_calls==9 && good.buffer.export_chunks==240);
    assert(item_calls==2 && size_calls==2 && text_calls==1);
    std::cout<<"SCHEMA "<<ns_ui_dialog_text::serialize(good,"test-nonce")<<'\n';
    reset();auto four=run({1,2,3,4});assert(four.complete && four.buffer.query_calls==24 && four.buffer.export_chunks==600);
    for(unsigned fault=1;fault<=8;++fault) {
        reset();dialog_fault=fault;unsigned disposed=dispose_calls;auto bad=run({5});
        assert(!bad.complete && bad.texts.empty() && !allocated && dispose_calls==disposed+1);
        if(fault==1)assert(!size_calls && !text_calls);
        if(fault==3 || fault==4)assert(!text_calls);
    }
    for(auto q:{std::string("^0"),std::string("line\nline"),std::string(255,'a'),std::string()}) {
        reset();question=q;assert(!run({5}).complete && !allocated);
    }
    reset();question="Save changes to \"NewSheep Filter Bench.tif\" before closing?";
    for(auto indices:{std::vector<unsigned>{},std::vector<unsigned>{1,2,3,4,5},std::vector<unsigned>{0},std::vector<unsigned>{5,5}}) {
        unsigned before=alloc_calls;auto r=run(indices);assert(!r.complete && alloc_calls==before);
    }
    // Authentic NewPtr succeeds, but this observer's mapped RAM extent refuses
    // its final64 bytes. There must be NO init/export and exactly one disposal.
    reset();unsigned old_ram_size=RAMSize;RAMSize=0x60200;unsigned a0=alloc_calls,d0=dispose_calls;
    auto unreadable=run({5});assert(!unreadable.complete && !unreadable.buffer.span_ok &&
        unreadable.buffer.allocation_returned && unreadable.buffer.alloc_err==0 &&
        unreadable.buffer.ptr==allocation_ptr && unreadable.buffer.export_chunks==0 &&
        unreadable.buffer.disposal_returned && alloc_calls==a0+1 && dispose_calls==d0+1 && !allocated && !item_calls && !text_calls);
    RAMSize=old_ram_size;
    for(bool half:{false,true}) {
        reset();psn_unwritten=!half;psn_half_written=half;unsigned d=dispose_calls;
        auto poisoned=run({5});assert(!poisoned.complete && dispose_calls==d+1 && !allocated && !item_calls && !text_calls);
        psn_unwritten=psn_half_written=false;
    }
    for(bool secondary:{false,true}) {
        reset();throw_text=true;throw_cleanup=secondary;unsigned d=dispose_calls;bool original=false;
        try {run({5});} catch(const std::runtime_error &e) {original=std::string(e.what())=="primary-host-observer-failure";}
        assert(original && dispose_calls==d+1 && item_calls==1 && text_calls==1);
        // A secondary nonreturning cleanup is uncertain, not a PASS. The fake
        // test owns its allocation and clears it after recording that outcome.
        if(secondary) {assert(allocated);allocated=false;} else assert(!allocated);
        throw_text=throw_cleanup=false;
    }
    reset();front_psn=101;auto changed=run({5});assert(!changed.complete && !allocated && !text_calls);front_psn=100;
    reset();alloc_memerr=-108;allocation_ptr=0;assert(!run({5}).complete);alloc_memerr=0;allocation_ptr=0x60000;
    reset();dispose_memerr=-110;assert(!run({5}).complete && !allocated);dispose_memerr=0;
    for(auto pair:{std::make_pair("init",ns_ui_dialog_text::init_thunk()),std::make_pair("item",ns_ui_dialog_text::item_thunk()),std::make_pair("size",ns_ui_dialog_text::size_thunk()),std::make_pair("text",ns_ui_dialog_text::text_thunk())}) {
        std::cout<<"THUNK "<<pair.first<<' ';for(auto b:pair.second)std::printf("%02x",b);std::cout<<'\n';
    }
    reset();actual_split=true;auto pair=run({6,7});assert(pair.complete && pair.texts.size()==2 && pair.buffer.query_calls==14 && pair.buffer.export_chunks==360);
    std::cout<<"ACTUAL-SPLIT "<<ns_ui_dialog_text::serialize(pair,"test-nonce")<<'\n';
    const std::string normal_prefix=split_prefix, normal_operand=split_operand;
    for(const auto &name:{"wrongfilename","whitespace","mixedquote","unmatchedquote","prefix","gap","overlap","reversed"}) {
        reset();split_prefix=normal_prefix;split_operand=normal_operand;split_rect_mode=0;
        if(std::string(name)=="wrongfilename")split_operand=std::string(1,char(0xd2))+"Other NewSheep Filter Bench.tif"+char(0xd3)+" before closing?";
        if(std::string(name)=="whitespace")split_operand=std::string(1,char(0xd2))+"NewSheep  Filter Bench.tif"+char(0xd3)+" before closing?";
        if(std::string(name)=="mixedquote")split_operand=std::string(1,char(0xd2))+"NewSheep Filter Bench.tif\" before closing?";
        if(std::string(name)=="unmatchedquote")split_operand=std::string(1,char(0xd2))+"NewSheep Filter Bench.tif before closing?";
        if(std::string(name)=="prefix")split_prefix="Save changes to another Adobe Photoshop document";
        if(std::string(name)=="gap")split_rect_mode=1;
        if(std::string(name)=="overlap")split_rect_mode=2;
        if(std::string(name)=="reversed")split_rect_mode=3;
        auto variant=run({6,7});assert(variant.complete && variant.texts.size()==2 && !allocated);
        std::cout<<"VARIANT "<<name<<' '<<ns_ui_dialog_text::serialize(variant,"test-nonce")<<'\n';
    }
    std::cout<<"dialog-text: ALL OK\n";
}
