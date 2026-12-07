/* Strict admitted-context marshalling is a separate link unit. The legacy
 * pure shim and launch-opcode tests do not depend on the OF context backend. */
#include "trampoline_ofci_shim.h"
#include <stdio.h>
#include <string.h>
#include <vector>
#include <new>

static inline uint32_t rd_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline void wr_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static int ofci_fail(char *err, size_t errsz, const char *msg)
{
	if (err && errsz) { strncpy(err, msg, errsz - 1); err[errsz - 1] = 0; }
	return -1;
}

namespace {
struct StrictCall {
    of_ci_context *ctx;
    const NsOfGuestMemoryProvider *m;
    NsOfGuestInvocation *inv=NULL;
    NsOfGuestWritePlan *plan=NULL;
    bool delivered=false, irreversible=false;
    NsOfGuestMemoryStatus status=NS_OF_GUEST_MEMORY_OK;
    std::vector<NsOfGuestSpan> inputs;
    StrictCall(of_ci_context *c,const NsOfGuestMemoryProvider *p):ctx(c),m(p) {}
    ~StrictCall() {
        of_ci_nvram_end_call(ctx,delivered);
        if (plan) m->release_plan(m->opaque,plan);
        if (inv) m->end(m->opaque,inv);
    }
    static bool valid(uint32_t ea,uint32_t n) {
        return !n || (ea && ea!=TRAMP_OFCI_SENTINEL && (uint64_t)ea+n<=UINT64_C(0x100000000));
    }
    bool read(uint32_t ea,uint32_t n,void *dst) {
        if (!valid(ea,n)) return false;
        if (!n) return true;
        status=m->read_copy(m->opaque,inv,ea,n,dst);
        if(status!=NS_OF_GUEST_MEMORY_OK) return false;
        inputs.push_back({ea,n}); return true;
    }
    bool string(uint32_t ea,std::vector<uint8_t> &dst,unsigned cap) {
        dst.clear();
        for(unsigned i=0;i<cap;++i) {
            if ((uint64_t)ea+i>UINT32_MAX) return false;
            uint8_t c;
            if(!read(ea+i,1,&c)) return false;
            dst.push_back(c); if(!c) return true;
        }
        return false;
    }
    static bool overlap(NsOfGuestSpan a,NsOfGuestSpan b) {
        return a.length && b.length &&
            (uint64_t)a.ea<(uint64_t)b.ea+b.length && (uint64_t)b.ea<(uint64_t)a.ea+a.length;
    }
    bool outputs(const std::vector<NsOfGuestSpan> &spans) {
        for(size_t i=0;i<spans.size();++i) {
            if(!valid(spans[i].ea,spans[i].length)) return false;
            for(const auto &in:inputs) if(overlap(spans[i],in)) return false;
            for(size_t j=0;j<i;++j) if(overlap(spans[i],spans[j])) return false;
        }
        // Trusted provider also rejects physical aliases and binds actual pages.
        status=m->plan_write(m->opaque,inv,spans.data(),(uint32_t)spans.size(),&plan);
        if(status!=NS_OF_GUEST_MEMORY_OK || !plan) return false;
        status=m->revalidate(m->opaque,plan);
        return status==NS_OF_GUEST_MEMORY_OK;
    }
};
}
int tramp_ofci_marshal_strict(of_ci_context *ctx,uint32_t ga,
                              const NsOfGuestMemoryProvider *m,
                              int *out_ret,char *err,size_t errsz) {
    if(!of_ci_nvram_begin_call(ctx)) return ofci_fail(err,errsz,"strict invocation unavailable/nested");
    if(!m || m->abi!=NS_OFCI_GUEST_MEMORY_ABI || m->struct_size!=sizeof(*m) ||
       !m->begin || !m->read_copy || !m->plan_write || !m->revalidate || !m->commit ||
       !m->release_plan || !m->end) {
        of_ci_nvram_end_call(ctx,false);
        return ofci_fail(err,errsz,"strict memory provider required; no pointer fallback");
    }
    StrictCall call(ctx,m);
    auto fail=[&](const char *why) {
        ofci_fail(err,errsz,why);
        return call.status==NS_OF_GUEST_MEMORY_UNREPORTED_FATAL?-2:-1;
    };
    try {
        call.status=m->begin(m->opaque,&call.inv);
        if(call.status!=NS_OF_GUEST_MEMORY_OK || !call.inv) return fail("strict CPU authority refused");
        uint8_t header[12];
        if(!call.read(ga,12,header)) return fail("header span refused");
        uint32_t ni=rd_be32(header+4),nr=rd_be32(header+8);
        if((uint64_t)3+ni+nr>OF_CI_MAX_CELLS || (uint64_t)ga+4*(3+ni+nr)>UINT64_C(0x100000000))
            return fail("CHRP cell count/address overflow");
        std::vector<uint8_t> service;
        if(!call.string(rd_be32(header),service,128)) return fail("service string refused");
        const char *svc=(const char *)service.data();
        unsigned want_in,want_out;
        bool known=of_ci_nvram_service_shape(svc,&want_in,&want_out)==0;
        bool method=!strcmp(svc,"call-method");
        if(method ? (ni<2||nr<1) : (known&&(ni!=want_in||nr!=want_out)))
            return fail("service schema/arity refused");
        // Unknown/forbidden schemas are rejected before any pointer argument
        // is read. The consuming context also enforces the target identity.
        if(of_ci_has_nvram_attachment(ctx) && !of_ci_nvram_attachment_shape(ctx,svc,ni,nr))
            return fail("attachment service schema refused");
        uint8_t args[OF_CI_MAX_CELLS*4]={0};
        if(!call.read(ga+12,ni*4,args)) return fail("argument span refused");
        of_cell host[OF_CI_MAX_CELLS]={0};
        host[0]=(of_cell)(uintptr_t)svc;host[1]=ni;host[2]=nr;
        for(unsigned i=0;i<ni;++i) host[3+i]=rd_be32(args+4*i);
        std::vector<uint8_t> text,input,output;
        int string_arg=-1,input_arg=-1,output_arg=-1;
        uint32_t input_len=0,output_cap=0;
        bool nextprop=false;
        if(!strcmp(svc,"finddevice") || !strcmp(svc,"open") || !strcmp(svc,"canon")) string_arg=0;
        if(!strcmp(svc,"getprop") || !strcmp(svc,"getproplen") || !strcmp(svc,"setprop") || !strcmp(svc,"nextprop")) string_arg=1;
        if(method || !strcmp(svc,"test")) string_arg=0;
        if(string_arg>=0) {
            if(!call.string((uint32_t)host[3+string_arg],text,!strcmp(svc,"call-method")?128:1024))
                return fail("bounded argument string refused");
            if(method && !strcmp((const char *)text.data(),"size") && (ni!=2||nr!=2))
                return fail("known method arity refused");
            host[3+string_arg]=(of_cell)(uintptr_t)text.data();
        }
        if(!strcmp(svc,"getprop")) {output_arg=2;output_cap=(uint32_t)host[6];}
        else if(!strcmp(svc,"setprop")) {input_arg=2;input_len=(uint32_t)host[6];}
        else if(!strcmp(svc,"read")) {output_arg=1;output_cap=(uint32_t)host[5];}
        else if(!strcmp(svc,"write")) {input_arg=1;input_len=(uint32_t)host[5];}
        else if(!strcmp(svc,"canon") || !strcmp(svc,"instance-to-path") || !strcmp(svc,"package-to-path")) {
            output_arg=1;output_cap=(uint32_t)host[5];
        } else if(!strcmp(svc,"nextprop")) {output_arg=2;output_cap=1024;nextprop=true;}
        if((uint64_t)input_len+output_cap>NS_OFCI_MAX_BUFFER_BYTES) return fail("buffer policy cap");
        if(input_arg>=0) {
            input.resize(input_len);
            if(!call.read((uint32_t)host[3+input_arg],input_len,input.data())) return fail("input buffer span refused");
            host[3+input_arg]=(of_cell)(uintptr_t)input.data();
        }
        uint32_t output_ea=output_arg>=0?(uint32_t)host[3+output_arg]:0;
        if(output_arg>=0) {
            output.resize(output_cap);
            host[3+output_arg]=(of_cell)(uintptr_t)output.data();
        }
        size_t actual=0;
        if(of_ci_nvram_stage(ctx,host,&actual)) return fail("OF staging refused");
        if(actual>output_cap) return fail("backend output extent refused");
        unsigned delivered_cells=of_ci_nvram_result_cells(ctx);
        if(delivered_cells>nr) return fail("result prefix overflow");
        std::vector<NsOfGuestSpan> spans;
        spans.push_back({ga+4*(3+ni),delivered_cells*4});
        if(output_arg>=0) spans.push_back({output_ea,(nextprop || !strcmp(svc,"read"))?(uint32_t)actual:output_cap});
        if(!call.outputs(spans)) return fail("output cohort authority refused");
        uint8_t results[OF_CI_MAX_CELLS*4]={0};
        for(unsigned i=0;i<delivered_cells;++i) wr_be32(results+4*i,(uint32_t)host[3+ni+i]);
        std::vector<NsOfGuestOutput> outputs;
        outputs.push_back({results,delivered_cells*4});
        if(output_arg>=0) outputs.push_back({output.data(),(uint32_t)actual});
        // No output descriptor allocation is allowed after durable publication.
        call.irreversible=true;
        if(of_ci_nvram_execute(ctx)) return fail("firmware persistence refused");
        call.status=m->commit(m->opaque,call.plan,outputs.data(),(uint32_t)outputs.size());
        if(call.status!=NS_OF_GUEST_MEMORY_OK) return fail("guest output publication refused/unreported");
        if(!of_ci_nvram_deliver(ctx,true)) {
            call.status=NS_OF_GUEST_MEMORY_UNREPORTED_FATAL;
            return fail("published result acknowledgment failed");
        }
        call.delivered=true;
        if(out_ret) *out_ret=of_ci_nvram_callback_result(ctx);
        return 0;
    } catch (const std::bad_alloc &) {
        if(call.irreversible) call.status=NS_OF_GUEST_MEMORY_UNREPORTED_FATAL;
        return fail("strict allocation failed; publication may be unreported");
    } catch (...) {
        call.status=NS_OF_GUEST_MEMORY_UNREPORTED_FATAL;
        return fail("provider/backend exception violates ABI; fatal/unreported");
    }
}

int tramp_ofci_marshal_attached(of_ci_context *ctx,uint32_t ga,
                              const NsOfGuestMemoryProvider *m,int *out_ret,char *err,size_t errsz) {
    if(!of_ci_has_nvram_attachment(ctx))
        return ofci_fail(err,errsz,"typed attachment required; no fallback");
    return tramp_ofci_marshal_strict(ctx,ga,m,out_ret,err,errsz);
}
