/* Nvram-only bounded flat pre-NK calls. Reuses the existing transaction engine;
 * unrelated services retain the legacy dispatcher and never enter strict mode. */
#include "trampoline_ofci_shim.h"
#include <string.h>
#include <stdio.h>
#include <vector>
#include <new>
#include <algorithm>
namespace {
uint32_t get32(const uint8_t *p) { return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3]; }
void put32(uint8_t *p,uint32_t v) { for(int i=3;i>=0;--i) {p[i]=uint8_t(v);v>>=8;} }
struct Flat {
    const TrampOfciFlatRam &r;
    uint8_t *span(uint32_t ea,uint32_t n) const {
        if (!n) return NULL;
        if (!r.host || !r.size || !ea || ea==TRAMP_OFCI_SENTINEL ||
            uint64_t(r.guest_base)+r.size>UINT64_C(0x100000000) ||
            uintptr_t(r.host)>UINTPTR_MAX-r.size || ea<r.guest_base ||
            n>r.size || uint64_t(ea)-r.guest_base>r.size-n) return NULL;
        return r.host+(ea-r.guest_base);
    }
    bool text(uint32_t ea,char *out,size_t cap,uint32_t &n) const {
        for(n=0;n<cap;++n) {
            if(uint64_t(ea)+n>UINT32_MAX) return false;
            const uint8_t *p=span(ea+n,1); if(!p) return false;
            out[n]=char(*p); if(!*p) {++n;return true;}
        }
        return false;
    }
};
bool overlap(uint32_t a,uint32_t an,uint32_t b,uint32_t bn) {
    return an&&bn&&uint64_t(a)<uint64_t(b)+bn&&uint64_t(b)<uint64_t(a)+an;
}
struct Call {
    of_ci_context *ctx;
    bool delivered=false;
    explicit Call(of_ci_context *c):ctx(c) {}
    ~Call() {of_ci_nvram_end_call(ctx,delivered);}
};
int fail(char *err,size_t n,const char *msg,int rc=-1) {
    if(err&&n) snprintf(err,n,"%s",msg); return rc;
}
}
static int marshal_legacy_nvram(of_ci_context *ctx,uint32_t ga,
    const TrampOfciFlatRam *ram,int *out_ret,char *err,size_t errsz,bool quarantined)
{
    if(!of_ci_has_legacy_nvram(ctx)) return 1;
    // Before the target is known this checker owns no call. Preserve legacy
    // fallback; raw dispatch separately refuses every nvram storage bypass.
    if(!ram) return fail(err,errsz,"flat pre-NK allocation contract absent",1);
    Flat f{*ram}; const uint8_t *header=f.span(ga,12);
    if(!header) return fail(err,errsz,"CI header outside flat RAM",1);
    const uint32_t ni=get32(header+4),nr=get32(header+8),svc_ea=get32(header);
    if(ni>OF_CI_MAX_CELLS||nr>OF_CI_MAX_CELLS||3+ni+nr>OF_CI_MAX_CELLS)
        return fail(err,errsz,"CI cell count overflow",1);
    uint8_t *frame=f.span(ga,4*(3+ni+nr));
    if(!frame) return fail(err,errsz,"complete CI frame outside flat RAM",1);
    char svc[128];uint32_t svc_n=0;
    if(!f.text(svc_ea,svc,sizeof svc,svc_n)) return fail(err,errsz,"unbounded service name",1);
    const bool method=!strcmp(svc,"call-method");
    const bool read=!strcmp(svc,"read"),write=!strcmp(svc,"write");
    if(!method&&!read&&!write&&strcmp(svc,"seek")) return 1;
    if(ni<(method?2u:1u)) return fail(err,errsz,"missing ihandle",1);
    const uint32_t ih=get32(frame+12+(method?4:0));
    if(!of_ci_legacy_nvram_instance(ctx,ih)) return 1;
    // Quarantine owns only this device. Unrelated and unclassified calls must
    // retain legacy dispatch even after a disk failure; exit refusal is separate.
    if(quarantined) return fail(err,errsz,"legacy nvram instance quarantined");
    if(ni!=(method?2u:3u)||nr!=(method?2u:1u)) return fail(err,errsz,"nvram schema mismatch");
    char name[64];uint32_t name_ea=0,name_n=0;
    if(method) {
        name_ea=get32(frame+12);
        if(!f.text(name_ea,name,sizeof name,name_n)||strcmp(name,"size"))
            return fail(err,errsz,"unsupported nvram method");
    }
    const uint32_t ret_ea=ga+4*(3+ni),ret_n=4*nr,input_n=4*(3+ni);
    const uint32_t data_ea=(read||write)?get32(frame+16):0;
    const uint32_t data_n=(read||write)?get32(frame+20):0;
    uint8_t *data=data_n?f.span(data_ea,data_n):NULL;
    if(data_n>8192||(data_n&&!data)) return fail(err,errsz,"complete payload outside flat RAM");
    // Every declared output is disjoint from all inputs and other outputs;
    // validate requested read extent even at EOF, then publish only actual bytes.
    if(overlap(ret_ea,ret_n,svc_ea,svc_n)||overlap(ret_ea,ret_n,name_ea,name_n)||
       (write&&overlap(ret_ea,ret_n,data_ea,data_n))||
       (read&&(overlap(data_ea,data_n,ga,input_n)||overlap(data_ea,data_n,ret_ea,ret_n)||
               overlap(data_ea,data_n,svc_ea,svc_n)||overlap(data_ea,data_n,name_ea,name_n))))
        return fail(err,errsz,"nvram input/output overlap");
    bool effects_started=false;
    try {
        std::vector<uint8_t> buffer(data_n);
        if(write&&data_n) memcpy(buffer.data(),data,data_n);
        of_cell cells[OF_CI_MAX_CELLS]={}; cells[0]=(of_cell)(uintptr_t)svc;cells[1]=ni;cells[2]=nr;
        for(uint32_t i=0;i<ni;++i) cells[3+i]=get32(frame+12+4*i);
        if(method) cells[3]=(of_cell)(uintptr_t)name;
        if(read||write) cells[4]=(of_cell)(uintptr_t)buffer.data();
        if(!of_ci_nvram_begin_call(ctx)) return fail(err,errsz,"nvram owner unavailable");
        Call call(ctx);size_t actual=0;
        if(of_ci_nvram_stage(ctx,cells,&actual)) return fail(err,errsz,"nvram staging refused");
        // Under the explicitly borrowed, immutable flat allocation contract,
        // all outputs were resolved before persistence; no later translation.
        effects_started=true;
        if(of_ci_nvram_execute(ctx)) {of_ci_nvram_deliver(ctx,false);return fail(err,errsz,"nvram persistence failed",-2);}
        if(actual>data_n) {of_ci_nvram_deliver(ctx,false);return fail(err,errsz,"invalid output extent",-2);}
        const unsigned returned=of_ci_nvram_result_cells(ctx);
        if(returned>nr) {of_ci_nvram_deliver(ctx,false);return fail(err,errsz,"invalid result extent",-2);}
        if(read&&actual) memcpy(data,buffer.data(),actual);
        for(unsigned i=0;i<returned;++i) put32(frame+4*(3+ni+i),(uint32_t)cells[3+ni+i]);
        const int callback=of_ci_nvram_callback_result(ctx);
        call.delivered=of_ci_nvram_deliver(ctx,true);
        if(!call.delivered) return fail(err,errsz,"nvram delivery failed",-2);
        if(out_ret) *out_ret=callback; return 0;
    } catch(...) { return fail(err,errsz,"nvram call exception",effects_started?-2:-1); }
}

int tramp_ofci_marshal_legacy_nvram(of_ci_context *ctx,uint32_t ga,
    const TrampOfciFlatRam *ram,int *out_ret,char *err,size_t errsz)
{
    return marshal_legacy_nvram(ctx,ga,ram,out_ret,err,errsz,false);
}

namespace { bool legacy_nvram_exit_failed=false; }
bool tramp_ofci_legacy_nvram_failed() { return legacy_nvram_exit_failed; }
int tramp_ofci_marshal_legacy_nvram_bound(TrampOfciLegacyNvramBinding *binding,
    uint32_t ga,int *out_ret,char *err,size_t errsz)
{
    if(!binding) return fail(err,errsz,"legacy nvram binding absent");
    const int rc=marshal_legacy_nvram(binding->ctx,ga,&binding->ram,out_ret,err,errsz,
        binding->refused || legacy_nvram_exit_failed);
    if(rc!=-2) return rc;
    // The write may already exist on disk. Return OF failure, never retry or
    // reset this process-lifetime latch by rebinding/unbinding another context.
    binding->refused=true;legacy_nvram_exit_failed=true;
    fprintf(stderr,"[OFCI-LEGACY-NVRAM] post-effect failure; binding quarantined; clean exit/Restart refused: %s\n",err?err:"");
    return -1;
}
