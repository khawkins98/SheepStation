// Evidence only: serving CPU bytes and guarded physical identity words. The
// absent gate performs no guest reads; these reads never authorize execution.
namespace wp4_dec_frame {
std::atomic<bool> enabled{false},active{false},pending_boundary{false};
Core &core(){static Core *value=new Core;return *value;}
static bool sink(void *,const char *data,size_t size){return fwrite(data,1,size,stderr)==size && fflush(stderr)==0;}
static bool ordinary(const char *name){const char *value=getenv(name);return !value || !*value;}
void init(){
    static bool done=false;if(done)return;done=true;
    core().configure(getenv("NS_WP4_DEC_FRAME"),ordinary("NS_WP3") && ordinary("NS_NW_DEC_PUBLISHED") &&
        ordinary("NS_EXC_ENTRY") && ordinary("NS_EXC_BARE"),sink,nullptr);
}
static bool supported(){
    ns_architecture_env environment{getenv("NS_ARCHITECTURE"),PrefsFindString("architecture"),
        getenv("NS_M18_GUEST_VM_OFF"),getenv("NS_M18_XLATE")};
    const auto architecture=ns_architecture_choose(environment);
    // #3451: guest VM on is the published policy (explicit =0 or the scoped default), not
    // environment.vm_off; unresolved is unsupported so evidence never opens before it.
    return NkSupervisorEnabled() && architecture.arch==NS_ARCHITECTURE_COHERENT && !architecture.refused_value &&
        ns_xlate_requested && ns_xlate_armed && ns_guest_vm_resolved() &&
        !wp4_arena_poll::scope_refusal(TrampolineLoaderRomIdentityBound(),
        TrampolineLoaderActiveRomIsExactV0228(),ns_guest_vm_on(),ns_m18_vm_shadow_active_flag!=0);
}
static bool word(uint32_t address,uint32_t &value){
    if(address<RAMBase || uint64_t(address)+4>uint64_t(RAMBase)+RAMSize || uint64_t(address)+4>0x100000000ull ||
        (address&3) || vm_is_mmio(address) || vm_is_mmio(address+3) ||
        !ns_host_span_readable(uintptr_t(VMBaseDiff+vm_wrap_address(address)),4))return false;
    value=vm_phys_read_memory_4(address);return true;
}
static Context context(const powerpc_registers *r){
    uint32_t cb_head=0;Context c;c.kdp=ns_nk_live_kdp_base(r->sdr1);
    c.readable=c.kdp>=0x14 && c.kdp==r->sprg[0] && word(c.kdp-8,c.tcb) && word(c.kdp-0x14,c.cb) &&
        c.tcb && c.cb && c.tcb<=0xffffff77u && word(c.tcb+0x88,c.tcb_cb) && c.tcb_cb==c.cb && word(c.cb,cb_head);
    return c;
}
void begin(const powerpc_registers *r){
    if(!enabled.load() || !core().wants(r->pc))return;
    const auto owner=identity(r);
    const bool scope=supported();core().begin(capture(*r),scope && owner.depth==1 && owner.cpu ? context(r):Context{},owner,scope);
}
void applied(const powerpc_registers *r){
    if(!supported()){core().stop("scope-changed");return;}
    core().applied(capture(*r),identity(r));
}
void boundary_active(const powerpc_registers *r,uint32_t pc){
    if(!supported() || r->pc!=pc){core().stop("boundary-scope-or-pc");return;}
    core().boundary(pc,identity(r));
}
uint64_t rfi_before_active(const powerpc_registers *r,RfiOperands operands){
    // Bind the actual locals consumed by ExcRfi/ns_wp3_rfi_compute, not a later
    // reconstruction. A helper changing them or their serving bank closes custody.
    if(r->pc!=operands.pc || r->srr0!=operands.srr0 || r->srr1!=operands.srr1 || r->msr!=operands.old_msr){core().stop("rfi-operands-changed");return 0;}
    if(!supported()){core().stop("rfi-scope");return 0;}
    return core().rfi_before(capture(*r),identity(r),operands.opcode,operands.next_pc,operands.next_msr,operands.fast);
}
void rfi_after_active(uint64_t token,const powerpc_registers *r){
    if(!supported()){core().stop("commit-scope");return;}
    const auto owner=identity(r);
    if(!core().owns(owner)){core().stop("commit-owner-scope");return;}
    core().rfi_after(token,capture(*r),context(r),owner);
}
}
