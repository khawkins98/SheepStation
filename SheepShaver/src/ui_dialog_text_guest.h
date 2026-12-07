// CPU-owned idle adapter ONLY. No RPC thread, interrupt, or ordinary snapshot
// executes these traps. Foreground/identity checks are stability evidence, not
// proof of general Dialog Manager reentrancy; native qualification is separate.
#ifndef NS_UI_DIALOG_TEXT_GUEST_H
#define NS_UI_DIALOG_TEXT_GUEST_H
#include "ui_dialog_text.h"
#include "ui_introspect.h"
#include "include/hle_guest_span.h"
#include "include/vm_guest_buffer.h"
#include "process_census_guest_full.h"
namespace ns_ui_dialog_text {
struct Layout {
    enum : unsigned { size=576, text=256, item=528, chunk=24, chunks=24, call_limit=24 };
    static bool guard(unsigned i) {
        return i<240 ? ns_process_census::GuestFullLayout::guard(i) :
            (i<text || (i>=512 && i<item) || (i>=530 && i<532) || i>=544);
    }
};
// Pascal argument order comes from Apple's MPW interfaces (GetDItem A98D,
// GetIText A990); GetHandleSize A025 is a register Memory Manager trap. The
// independent assembler pins all byte sequences; void Dialog APIs have no OSErr.
inline std::vector<uint8_t> init_thunk() {
    return {0x72,0x00,0x32,0x3c,0x00,0x8f,0x20,0xfc,0xa5,0xa5,0xa5,0xa5,
            0x51,0xc9,0xff,0xf8,0x4e,0x75}; // 144 longs, no pointer outside allocation
}
inline std::vector<uint8_t> item_thunk() {
    return {0x2f,0x0a,0x24,0x48, // save A2; retain allocation
      0x35,0x7c,0xa5,0xa5,0x02,0x10,
      0x25,0x7c,0xa5,0xa5,0xa5,0xa5,0x02,0x14,
      0x25,0x7c,0xa5,0xa5,0xa5,0xa5,0x02,0x18,
      0x25,0x7c,0xa5,0xa5,0xa5,0xa5,0x02,0x1c,
      0x2f,0x02,0x3f,0x03, // dialog D2, itemNo D3
      0x41,0xea,0x02,0x10,0x2f,0x08, // VAR itemType
      0x41,0xea,0x02,0x14,0x2f,0x08, // VAR Handle
      0x41,0xea,0x02,0x18,0x2f,0x08, // VAR Rect
      0xa9,0x8d,0x24,0x5f,0x4e,0x75};
}
inline std::vector<uint8_t> size_thunk() {
    return {0xa0,0x25,0x32,0x38,0x02,0x20,0x4e,0x75}; // A0 Handle; D0 Size; D1 MemErr
}
inline std::vector<uint8_t> text_thunk() {
    return {0x43,0xe8,0x01,0x00, // Str255 output, all 256 bytes owned
      0x32,0x3c,0x00,0x3f,0x22,0xfc,0xa5,0xa5,0xa5,0xa5,0x51,0xc9,0xff,0xf8,
      0x2f,0x02,0x41,0xe8,0x01,0x00,0x2f,0x08,0xa9,0x90,0x4e,0x75};
}
class GuestAPI final : public API {
    std::array<uint8_t,Layout::size> bytes{};
    ns_process_census::GuestBufferReceipt receipt;
    uint32_t expected;
    bool owned=false, failed=false;
    std::vector<std::string> calls;
    static uint32_t entry(unsigned which) {
        static const std::array<uint32_t,8> entries=[] {
            std::array<uint32_t,8> a{};
            std::vector<std::vector<uint8_t>> b={init_thunk(),item_thunk(),size_thunk(),text_thunk(),
                ns_process_census::guest_full_query_thunk(0x37),ns_process_census::guest_full_query_thunk(0x39),
                ns_process_census::guest_memory_thunk(true),ns_process_census::guest_memory_thunk(false)};
            for(unsigned i=0;i<a.size();++i)a[i]=uint32(SheepProc(b[i].data(),b[i].size()));
            return a;
        }(); return entries[which];
    }
    static bool read(uint32_t address,unsigned length,uint32_t &out) {
        const uint8_t *p=ns_hle_guest_span_access(NS_HLE_SITE_UI_SNAPSHOT,address,length,VMGB_ACCESS_READ);
        if(!p)return false;
        out=0;for(unsigned i=0;i<length;++i)out=(out<<8)|p[i];return true;
    }
    uint32_t word(unsigned off) const {
        return uint32_t(bytes[off])<<24|uint32_t(bytes[off+1])<<16|uint32_t(bytes[off+2])<<8|bytes[off+3];
    }
    uint16_t shortword(unsigned off) const { return uint16_t(bytes[off])<<8|bytes[off+1]; }
    bool export_all() {
        static const uint32_t code=[] { auto b=ns_process_census::guest_full_export_thunk(); return uint32(SheepProc(b.data(),b.size())); }();
        for(unsigned off=0;off<Layout::size;off+=Layout::chunk) {
            if(receipt.export_chunks>=Layout::chunks*(Layout::call_limit+1))return false;
            if(!owned || uint64_t(receipt.ptr)+off+Layout::chunk>UINT64_C(0x100000000))return false;
            M68kRegisters r={}; r.a[0]=receipt.ptr+off;
            for(unsigned i=1;i<=6;++i)r.d[i]=0xdeadbeef;
            Execute68k(code,&r); ++receipt.export_chunks;
            if(r.a[0]!=receipt.ptr+off+24 || r.a[2])return false;
            for(unsigned i=0;i<6;++i) {
                if(r.d[i+1]==0xdeadbeef)return false;
                for(unsigned j=0;j<4;++j)bytes[off+i*4+j]=r.d[i+1]>>(24-8*j);
            }
        }
        receipt.guards_valid=true;
        for(unsigned i=0;i<bytes.size();++i)
            if(Layout::guard(i) && bytes[i]!=0xa5)receipt.guards_valid=false;
        return receipt.guards_valid;
    }
    void record(unsigned which,const M68kRegisters &r,unsigned chunks,bool exported,bool same_dialog,unsigned af0) {
        using namespace ns_process_census;
        static const char *names[]={"initialize","GetDialogItem","GetHandleSize","GetDialogItemText","GetCurrentProcess","GetFrontProcess"};
        const std::string raw(reinterpret_cast<const char *>(bytes.data()),bytes.size());
        calls.push_back("{\"api\":"+quoted(names[which])+",\"returned\":true,\"rawD0Hex\":"+quoted(hex(r.d[0]))
            +",\"memoryErr\":"+(which==2?std::to_string(int16_t(r.d[1]&0xffff)):"null")
            +",\"dserrAfter\":"+std::to_string(af0)+",\"exportChunks\":"+std::to_string(receipt.export_chunks-chunks)
            +",\"exported\":"+(exported?"true":"false")+",\"sameDialogAfter\":"+(same_dialog?"true":"false")
            +",\"ownedBufferHex\":"+quoted(byte_hex(raw))+"}");
    }
    bool call(unsigned which, M68kRegisters &r) {
        if(failed || !owned || receipt.query_calls>=Layout::call_limit || ReadMacInt16(0xaf0) || !dialog(expected))return failed=true,false;
        ++receipt.query_calls;
        Execute68k(entry(which),&r);
        // Full readback and clean AF0 after EVERY returned API. MemErr is used
        // only by Size/NewPtr/DisposePtr, never invented for a void Dialog API.
        const unsigned af0=ReadMacInt16(0xaf0), chunks=receipt.export_chunks;
        const bool exported=export_all(), same_dialog=dialog(expected);
        record(which,r,chunks,exported,same_dialog,af0);
        if(r.a[2] || af0 || !exported || !same_dialog)return failed=true,false;
        return true;
    }
    bool psn(unsigned which, PSN &out) {
        M68kRegisters r={};r.a[0]=receipt.ptr;
        if(!call(which,r) || int16_t(r.d[0]&0xffff))return false;
        out.high=word(16);out.low=word(20);
        // A poisoned/half-written output is not an identity even though the
        // generic canonical predicate accepts many nonzero high words. Refuse
        // BEFORE any Dialog Manager API, not merely at the eventual consumer.
        return out.high!=0xa5a5a5a5u && out.low!=0xa5a5a5a5u && out.canonical();
    }
public:
    explicit GuestAPI(uint32_t w):expected(w) {}
    bool dialog(uint32_t w) override {
        // WindowList is process-switched low memory, bound by the outer and inner
        // authentic PSN brackets. Same PSN alone cannot authorize a changed dialog.
        uint32_t head=0,kind=0,visible=0,active=0;
        return w && w==expected && uint64_t(w)+0xac<=UINT64_C(0x100000000) &&
            guest_ptr_ok(w) && guest_range_ok(w+0xab) &&
            read(0x09d6,4,head) && read(w+0x6c,2,kind) && read(w+0x6e,1,visible) && read(w+0x6f,1,active) &&
            head==w && kind==2 && visible && active;
    }
    bool allocate() override {
        receipt.selected=true;receipt.size=Layout::size;receipt.dserr_before=ReadMacInt16(0xaf0);
        if(receipt.dserr_before || !dialog(expected))return false;
        M68kRegisters r={};r.d[0]=Layout::size;r.d[1]=0x8000;
        Execute68k(entry(6),&r);receipt.allocation_returned=true;receipt.ptr=r.a[0];receipt.alloc_err=int16_t(r.d[1]&0xffff);
        receipt.span_ok=receipt.ptr && !(receipt.ptr&3) && guest_ptr_ok(receipt.ptr) &&
            uint64_t(receipt.ptr)+Layout::size<=UINT64_C(0x100000000) && guest_range_ok(receipt.ptr+Layout::size-1);
        // NewPtr's authentic successful nonnil return establishes ownership;
        // host observer readability is a separate predicate. An unreadable span
        // must never be initialized/exported, but still requires DisposePtr.
        owned=!receipt.alloc_err && receipt.ptr;
        if(receipt.alloc_err || !receipt.span_ok)return false;
        r={};r.a[0]=receipt.ptr;Execute68k(entry(0),&r);
        const unsigned af0=ReadMacInt16(0xaf0), chunks=receipt.export_chunks;
        const bool exported=export_all(), same_dialog=dialog(expected);
        record(0,r,chunks,exported,same_dialog,af0);
        if(af0 || !exported || !same_dialog)return failed=true,false;
        return true;
    }
    bool current(PSN &p) override {return psn(4,p);}
    bool front(PSN &p) override {return psn(5,p);}
    bool item(uint32_t w,unsigned i,Item &out) override {
        M68kRegisters r={};r.a[0]=receipt.ptr;r.d[2]=w;r.d[3]=i;
        if(!call(1,r))return false;
        out.index=i;out.type=shortword(528);out.handle=word(532);
        for(unsigned j=0;j<4;++j)out.rect[j]=int16_t(shortword(536+2*j));
        return true;
    }
    bool size(uint32_t h,uint32_t &out) override {
        // Validate the master-pointer slot, not its movable contents. Only the
        // Memory Manager determines the extent; no host-owned text buffer exists.
        if(!guest_ptr_ok(h) || !guest_range_ok(h+3))return false;
        M68kRegisters r={};r.a[0]=h;r.d[1]=0x8000;
        if(!call(2,r) || int16_t(r.d[1]&0xffff))return false;
        out=r.d[0];return int32_t(out)>=0;
    }
    bool text(uint32_t h,std::string &out) override {
        M68kRegisters r={};r.a[0]=receipt.ptr;r.d[2]=h;
        if(!call(3,r))return false;
        const unsigned len=bytes[256];if(len>=255)return false;
        out.assign(reinterpret_cast<const char *>(bytes.data()+257),len);return true;
    }
    std::string evidence() override {
        std::string j="[";for(unsigned i=0;i<calls.size();++i) {if(i)j+=',';j+=calls[i];}return j+"]";
    }
    bool finish(ns_process_census::GuestBufferReceipt &out) override {
        if(owned) {
            M68kRegisters r={};r.a[0]=receipt.ptr;r.d[1]=0x8000;receipt.disposal_attempted=true;
            Execute68k(entry(7),&r);receipt.disposal_returned=true;owned=false;receipt.dispose_err=int16_t(r.d[1]&0xffff);
            if(receipt.dispose_err)failed=true;
        }
        receipt.dserr_after=ReadMacInt16(0xaf0);
        if(receipt.dserr_after)failed=true;
        out=receipt;
        return !failed && receipt.allocation_returned && receipt.span_ok && !receipt.alloc_err &&
            receipt.guards_valid && receipt.disposal_returned && !receipt.dispose_err;
    }
};
inline std::string guest_dialog_text(uint32_t w,const std::vector<unsigned> &indices,const std::string &nonce) {
    // The only installed provider is SynchIdleTime's EMUL_OP idle seam. The
    // Memory Manager forbids interrupt-time GetHandleSize; no IRQ/RPC fallback.
    // Nested idle cannot consume another request while ui_introspect's active
    // guard is held. These are required entry limits, not general reentrancy proof.
    Result r;
    if (ReadMacInt32(XLM_RUN_MODE)!=MODE_EMUL_OP) { r.reason="not-emul-op"; return serialize(r,nonce); }
    fprintf(stderr,"[UI-DIALOG-TEXT] BEGIN nonce=%s window=%08x items=%zu max_calls=24 max_export_chunks=600\n",nonce.c_str(),w,indices.size());
    fflush(stderr);
    GuestAPI api(w);r=capture(api,w,indices);
    fprintf(stderr,"[UI-DIALOG-TEXT] END nonce=%s complete=%u reason=%s calls=%u chunks=%u disposed=%u af0=%04x\n",nonce.c_str(),r.complete,r.reason,r.buffer.query_calls,r.buffer.export_chunks,r.buffer.disposal_returned,r.buffer.dserr_after);
    fflush(stderr);return serialize(r,nonce);
}
} // namespace ns_ui_dialog_text
#endif
