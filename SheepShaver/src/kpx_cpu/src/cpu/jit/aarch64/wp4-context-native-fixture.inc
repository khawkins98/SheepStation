/* Asset-free layered fixture: real D-form compiler/operations and callback
 * custody, plus the production portable join model. ROM scope, live CPU
 * ownership and final physical RFI readback still require the live arm. */
#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern "C" uint64_t ns_wp4_native_test_guard(uint32_t,bool,bool=false);
static Wp4NativeRecord wp4_fx_last;
static uint32_t wp4_fx_last_refusal;
static wp4_context_return::Sample wp4_fx_sample;
static wp4_path_census::Sample wp4_fx_path;
static bool wp4_fx_path_model;
static uint32_t wp4_fx_ea,wp4_fx_value,wp4_fx_kdp;
static const void *wp4_fx_pointer;
static unsigned wp4_fx_calls,wp4_fx_refused,wp4_fx_bad;
static bool wp4_fx_model;
static void wp4_fx_sink(const Wp4NativeRecord &r,uint32_t refusal)
{
    wp4_fx_last=r; wp4_fx_last_refusal=refusal; ++wp4_fx_calls;
    if (refusal) { ++wp4_fx_refused; wp4_fx_sample.interrupted=true; }
    else if (r.ea!=wp4_fx_ea || r.value!=wp4_fx_value || r.served!=wp4_fx_pointer) {
        ++wp4_fx_bad; wp4_fx_sample.interrupted=true;
    } else if (wp4_fx_path_model) {
        wp4_fx_path.observe(wp4_path_census::site_at(uint32_t(r.pc_opcode>>32)),
            uint32_t(r.pc_opcode),r.ea,r.value,wp4_fx_kdp);
    } else if (wp4_fx_model) {
        const uint32_t pc=uint32_t(r.pc_opcode>>32),op=uint32_t(r.pc_opcode);
        wp4_fx_sample.observe(wp4_context_return::site_at(pc),op,r.ea,r.value,wp4_fx_kdp,true);
    }
    // Deliberately clobber caller registers, all vector upper halves, flags
    // and FP control. The generated barrier must preserve all live JIT state;
    // the C ABI alone preserves only D8-D15, not their full Q registers.
    __asm__ volatile(
        "mov x0,#17\n mov x1,#19\n mov x2,#23\n mov x3,#29\n mov x4,#31\n"
        "mov x5,#37\n mov x6,#41\n mov x7,#43\n mov x8,#47\n mov x9,#0\n"
        "msr fpcr,x9\n mov x9,#1\n msr fpsr,x9\n cmp x0,x0\n"
        "movi v0.16b,#90\n movi v1.16b,#90\n movi v2.16b,#90\n movi v3.16b,#90\n"
        "movi v4.16b,#90\n movi v5.16b,#90\n movi v6.16b,#90\n movi v7.16b,#90\n"
        "movi v8.16b,#90\n movi v9.16b,#90\n movi v10.16b,#90\n movi v11.16b,#90\n"
        "movi v12.16b,#90\n movi v13.16b,#90\n movi v14.16b,#90\n movi v15.16b,#90\n"
        "movi v16.16b,#90\n movi v17.16b,#90\n movi v18.16b,#90\n movi v19.16b,#90\n"
        "movi v20.16b,#90\n movi v21.16b,#90\n movi v22.16b,#90\n movi v23.16b,#90\n"
        "movi v24.16b,#90\n movi v25.16b,#90\n movi v26.16b,#90\n movi v27.16b,#90\n"
        "movi v28.16b,#90\n movi v29.16b,#90\n movi v30.16b,#90\n movi v31.16b,#90\n"
        ::: "x0","x1","x2","x3","x4","x5","x6","x7","x8","x9","cc",
            "v0","v1","v2","v3","v4","v5","v6","v7","v8","v9","v10","v11",
            "v12","v13","v14","v15","v16","v17","v18","v19","v20","v21","v22",
            "v23","v24","v25","v26","v27","v28","v29","v30","v31");
}
static void wp4_fx_replay(const Wp4NativeRecord &r)
{
    wp4_native_completed(r.regs,r.pc_opcode,r.ea,r.value,r.served,r.site,
                         r.generation,r.fault_before);
}
static bool wp4_fx_bank(JitCompilerState &jit, powerpc_registers *regs,uint8_t *memory,bool census=false)
{
    alignas(16) uint8_t snapshots[1584]={};
    auto snapshot=[&](unsigned off) {
        for (unsigned reg=0;reg<31;++reg) a64_str_imm(jit.emit, reg,28,off+reg*8);
        emit32(jit, 0xD53B4210u); a64_str_imm(jit.emit, 16,28,off+248);
        emit32(jit, 0xD53B4410u); a64_str_imm(jit.emit, 16,28,off+256);
        emit32(jit, 0xD53B4430u); a64_str_imm(jit.emit, 16,28,off+264);
        for (unsigned q=0;q<32;++q)
            emit32(jit, 0x3D800000u | (((off+272+q*16)/16)<<10) | (28u<<5) | q);
        emit32(jit, 0x910003F0u); a64_str_imm(jit.emit, 16,28,1568+(off?8:0));
        a64_ldr_imm(jit.emit, 16,28,off+128);
    };
    jit_cache_begin_write(); jit.emit.code_ptr=jit_cache_wp;
    uint32_t *entry=jit.emit.code_ptr;
    emit_wp4_native_bank_save(jit);
    a64_mov_reg(jit.emit, RSTATE,0); a64_mov_reg(jit.emit, 28,2);
    a64_mov_reg(jit.emit, RSHADOW_BASE,1);
    for (unsigned reg=0;reg<31;++reg)
        if (reg!=18 && reg!=RSTATE && reg!=RSHADOW_BASE && reg!=28 && reg!=29)
            emit_load_imm64(jit, reg,0x1234567800000000ull+reg);
    emit_load_imm32(jit, 0,0);
    for (unsigned q=0;q<32;++q) {
        unsigned imm=q+1;
        emit32(jit, 0x4F00E400u | ((imm>>5)<<16) | ((imm&31u)<<5) | q);
    }
    emit_load_imm32(jit, 16,0xa0000000u); emit32(jit, 0xD51B4210u);
    emit_load_imm32(jit, 16,0x00400000u); emit32(jit, 0xD51B4410u);
    emit_load_imm32(jit, 16,0x08000000u); emit32(jit, 0xD51B4430u);
    uint32_t *before=jit.emit.code_ptr;
    uint32_t *site=emit_wp4_native_begin(jit, census);
    a64_ldr_w_reg(jit.emit, 1,RSHADOW_BASE,0); emit32(jit, 0x5AC00821u);
    snapshot(0);
    emit_wp4_native_complete(jit, census?0x00f24478u:0x00f2462cu,
        census?0x837f0064u:0x80de0088u,site,false,1,0);
    const size_t bytes=(jit.emit.code_ptr-before)*4u-((31u+6u+32u+3u)*4u);
    snapshot(784);
    emit_wp4_native_bank_restore(jit); a64_ret(jit.emit);
    jit_cache_wp=jit.emit.code_ptr; const size_t n=(jit.emit.code_ptr-entry)*4u;
    jit_cache_flush(entry,n); jit_cache_end_write(entry,n);
    wp4_fx_model=false; wp4_fx_ea=0;wp4_fx_value=0x12345678u;wp4_fx_pointer=memory;
    memory[0]=0x12;memory[1]=0x34;memory[2]=0x56;memory[3]=0x78;
    const unsigned calls=wp4_fx_calls,bad=wp4_fx_bad,refused=wp4_fx_refused;
    ((void (*)(powerpc_registers *,uint8_t *,void *))(void *)entry)(regs,memory,snapshots);
    uint64_t before_sp,after_sp;
    memcpy(&before_sp,snapshots+1568,8); memcpy(&after_sp,snapshots+1576,8);
    const bool ok=!memcmp(snapshots,snapshots+784,784) && after_sp==before_sp+32 &&
        wp4_fx_calls==calls+1 && wp4_fx_bad==bad && wp4_fx_refused==refused && bytes<=(census?1536u:1024u);
    fprintf(stderr,"[JIT-WP4-CONTEXT-BANK] bytes=%zu sp=%u bank=%u %s\n",bytes,
        unsigned(after_sp==before_sp+32),unsigned(!memcmp(snapshots,snapshots+784,784)),ok?"PASS":"FAIL");
    return ok;
}
#endif
bool ppc_jit_aarch64_test_wp4_context_native(uint8_t *ram,size_t size,powerpc_registers *regs)
{ JitCompilerState jit{};
#if defined(PPC_JIT_STANDALONE_HARNESS)
    (void)ram;(void)size;(void)regs; return false;
#else
    using namespace wp4_context_return;
    const uint32_t base=jit_ram_guest_base(ram);
    if (base || size<0x01000000u) return false;
    auto *raw=(uint32_t *)(void *)regs;
    auto put=[&](uint32_t ea,uint32_t value) { uint8_t *p=ram+ea;
        p[0]=value>>24;p[1]=value>>16;p[2]=value>>8;p[3]=value; };
    auto get=[&](uint32_t ea) {const uint8_t *p=ram+ea;
        return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];};
    const bool requested=wp4_native_requested();
    Wp4NativeSink saved=wp4_native_sink;wp4_native_sink=&wp4_fx_sink;
    const bool old_active=wp4_ext_trial::active,old_open=wp4_ext_trial::context_open;
    wp4_ext_trial::active=wp4_ext_trial::context_open=true;
    wp4_fx_calls=wp4_fx_refused=wp4_fx_bad=0; wp4_native_fixture_drop=0;
    if (const char *m=getenv("NS_TEST_JIT_WP4_CONTEXT_MUTANT"))
        wp4_native_fixture_drop=(unsigned)strtoul(m,nullptr,0);
    __atomic_store_n(&ns_wp4_native_fault_ordinal,0u,__ATOMIC_RELEASE);
    const uint32_t kdp=0x10000,from=0x20000,from_cb=0x22000,to=0x24000,
        first=0x26000,late=0x28000,origin=0x00f24fdc,resume=0x6806e1a0,sp=0x2a000;
    struct Operand {uint32_t ea,value;};
    const Operand path[]={{from+0x88,from_cb},{from_cb+0xfc,origin},{to+0x88,first},
        {kdp-8,to},{kdp-20,first},{kdp-20,late},{to+0x88,late},
        {late+0xfc,resume},{late+0x10c,sp},{kdp+4,sp}};
    bool ok=true,guarded=false,path_run=false;
    uint64_t path_digest=1469598103934665603ull;
    uint64_t real_traps=0;
    auto run=[&](int step,uint32_t ea,uint32_t value) {
        ppc_jit_aarch64_flush(); const wp4_context_return::Site site=path_run ?
            wp4_context_return::Site{wp4_path_census::sites[step].pc,wp4_path_census::sites[step].word}:sites[step];
        put(site.pc,site.word);put(site.pc+4,0x48000000u|((0x00f24b00u-site.pc-4)&0x03fffffcu));
        const bool load=(site.word>>26)==32;const unsigned ra=(site.word>>16)&31,rd=(site.word>>21)&31;
        raw[PPCR_GPR(ra)/4]=ea-uint32_t(int32_t(int16_t(site.word)));
        if (load) put(ea,value); else raw[PPCR_GPR(rd)/4]=value;
        raw[PPCR_PC/4]=site.pc;raw[PPCR_MSR/4]=0;raw[PPCR_SPCFLAGS/4]=0;
        wp4_fx_ea=ea;wp4_fx_value=value;wp4_fx_pointer=ram+ea;
        ppc_jit_block block={};
        if (!ppc_jit_aarch64_compile(site.pc,ram,size,&block) || !block.code || !block.complete) return false;
        if (path_run) {
            // Raw per-invocation digest; ASLR means separate processes need
            // not match. The plain-emitter byte comparison below is in-image.
            for (size_t i=0;i<block.code_size;++i) {
                path_digest^=((const uint8_t *)block.code)[i];path_digest*=1099511628211ull;
            }
        }
        if (guarded) {
            put(ea,value); // Equal bytes cannot reveal whether the word faulted.
            if (ns_wp4_native_test_guard(ea,true,path_run)==UINT64_MAX) return false;
        }
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)block.code, regs);
        if (guarded) real_traps=ns_wp4_native_test_guard(ea,false);
        bool result=raw[PPCR_PC/4]==0x00f24b00u && (load?raw[PPCR_GPR(rd)/4]:get(ea))==value;
        if (path_run && !wp4_path_requested()) {
            // Compare actual bytes to the ordinary no-observer D-form route
            // inside this process, with stable helper addresses and code base.
            std::vector<uint8_t> bytes((uint8_t *)block.code,(uint8_t *)block.code+block.code_size);
            wp4_native_fixture_plain=true;ppc_jit_aarch64_flush();
            ppc_jit_block plain={};
            const bool identical=ppc_jit_aarch64_compile(site.pc,ram,size,&plain) && plain.complete &&
                plain.code_size==bytes.size() && !memcmp(plain.code,bytes.data(),bytes.size());
            fprintf(stderr,"[JIT-WP4-PATH-OFF-BYTES] pc=%08x bytes=%zu equal=%u\n",
                site.pc,bytes.size(),unsigned(identical));
            result=identical && result;
            wp4_native_fixture_plain=false;
        }
        return result;
    };
    for (bool replacement:{false,true}) {
        wp4_fx_sample={};wp4_fx_sample.interrupted_pc=origin;wp4_fx_kdp=kdp;wp4_fx_model=true;
        for (int i=0;i<end;++i) {
            if (!replacement && (i==publish_replacement || i==replace_context)) continue;
            Operand o=path[i];if (!replacement && (i==load_pc || i==load_sp)) o.ea+=first-late;
            ok=run(i,o.ea,o.value)&&ok;
        }
        const bool joined=wp4_fx_sample.agrees({resume,sp,to,replacement?late:first});
        const unsigned mask=replacement?0x3ffu:0x39fu;
        const bool pass=requested ? joined && wp4_fx_sample.native_steps==mask &&
            !wp4_fx_sample.interp_steps : !wp4_fx_calls;
        fprintf(stderr,"[JIT-WP4-CONTEXT-JOIN] path=%s requested=%u native=%03x %s\n",
            replacement?"late":"direct",unsigned(requested),wp4_fx_sample.native_steps,pass?"PASS":"FAIL");
        ok=ok&&pass;
    }
    if (requested) {
        const auto rec=wp4_fx_last;
        auto refused=[&](const char *name,const Wp4NativeRecord &r) {
            const unsigned n=wp4_fx_refused;
            wp4_fx_model=false;wp4_fx_replay(r);
            const bool pass=wp4_fx_refused==n+1;
            fprintf(stderr,"[JIT-WP4-CONTEXT-CUSTODY] case=%s %s\n",name,pass?"PASS":"FAIL");ok=ok&&pass;
        };
        __atomic_store_n(&ns_wp4_native_fault_ordinal,rec.fault_before+1,__ATOMIC_RELEASE);
        refused("equal-value-fault",rec);
        __atomic_store_n(&ns_wp4_native_fault_ordinal,rec.fault_before,__ATOMIC_RELEASE);
        jit_cache_begin_write();uint32_t *site=const_cast<uint32_t *>(rec.site);const uint32_t word=*site;
        *site=0x94000000u;jit_cache_end_write(site,4);refused("already-patched-bl",rec);
        jit_cache_begin_write();*site=word^1u;jit_cache_end_write(site,4);refused("different-native-register",rec);
        jit_cache_begin_write();*site=word;jit_cache_end_write(site,4);
        ++wp4_native_cache_epoch;refused("recycled-code-epoch",rec);--wp4_native_cache_epoch;
        auto changed=rec;changed.pc_opcode^=1u;refused("changed-source-opcode",changed);
        changed=rec;changed.pc_opcode=uint64_t(uint32_t(rec.pc_opcode>>32)+4u)<<32|uint32_t(rec.pc_opcode);
        refused("unpinned-source-site",changed);
        changed=rec;changed.site=reinterpret_cast<const uint32_t *>(UINTPTR_MAX-3u);
        refused("out-of-cache-site",changed);
        const unsigned n=wp4_fx_calls;
        wp4_ext_trial::active=false;ok=run(save_context,path[0].ea,path[0].value)&&ok;
        wp4_ext_trial::active=true;wp4_ext_trial::context_open=false;
        ok=run(save_context,path[0].ea,path[0].value)&&ok;
        ok=ok&&wp4_fx_calls==n;
        fprintf(stderr,"[JIT-WP4-CONTEXT-WINDOW] calls=%u %s\n",wp4_fx_calls-n,wp4_fx_calls==n?"PASS":"FAIL");
        wp4_ext_trial::context_open=true;
        ok=wp4_fx_bank(jit, regs,ram+0x30000)&&ok;
        if (const char *handler=getenv("NS_TEST_FAULT_HANDLER")) {
            if (!strcmp(handler,"1")) {
                const unsigned refused_before=wp4_fx_refused,calls_before=wp4_fx_calls;
                guarded=true;
                const bool completed=run(publish_task,path[publish_task].ea,path[publish_task].value);
                guarded=false;
                const auto &r=wp4_fx_last;
                const bool original=*r.site==wp4_context_native::access_word(uint32_t(r.pc_opcode));
                const bool epoch=r.generation==wp4_native_generation();
                const uint64_t ordinal=__atomic_load_n(&ns_wp4_native_fault_ordinal,__ATOMIC_ACQUIRE);
                const bool operands=r.ea==wp4_fx_ea && r.value==wp4_fx_value && r.served==wp4_fx_pointer;
                const bool pass=completed && real_traps==1 && wp4_fx_calls==calls_before+1 &&
                    wp4_fx_refused==refused_before+1 && wp4_fx_last_refusal==wp4_context_native::fault &&
                    ordinal==r.fault_before+1 && original && epoch && operands;
                fprintf(stderr,"[JIT-WP4-CONTEXT-REAL-FAULT] completed=%u traps=%llu ordinal=%llu->%llu "
                    "refusal=%x original=%u epoch=%u operands=%u %s\n",unsigned(completed),
                    (unsigned long long)real_traps,(unsigned long long)r.fault_before,
                    (unsigned long long)ordinal,wp4_fx_last_refusal,unsigned(original),unsigned(epoch),
                    unsigned(operands),pass?"PASS":"FAIL");
                ok=ok&&pass;
            }
        }
    }
    // Three real compiled D-form loads, independently gated from the original
    // direct/late fixtures above. No ROM, media or guest application is involved.
    path_run=true;wp4_fx_path_model=true;wp4_fx_model=false;
    const bool census=wp4_path_requested();
    const bool old_path=wp4_ext_trial::path_open;
    const uint32_t old_total=wp4_ext_trial::path_attempts_left,old_window=wp4_ext_trial::path_window_left;
    wp4_ext_trial::path_open=true;
    wp4_ext_trial::path_attempts_left=wp4_path_census::attempt_cap;
    wp4_ext_trial::path_window_left=wp4_path_census::window_cap;
    wp4_fx_path={};wp4_fx_kdp=kdp;
    const unsigned initial_calls=wp4_fx_calls;
    ok=run(0,from+0x64,0x800000u)&&ok;
    ok=run(1,first+0xfc,resume)&&ok;
    ok=run(2,kdp+4,sp)&&ok;
    bool joined=!strcmp(wp4_fx_path.supplier(true,false,resume,sp,false),"fast-tail-suppliers-joined");
    ok=(census ? joined && wp4_fx_calls==initial_calls+3 : wp4_fx_calls==initial_calls)&&ok;
    fprintf(stderr,"[JIT-WP4-PATH-JOIN] requested=%u seen=%x digest=%016llx %s\n",
        unsigned(census),wp4_fx_path.seen,(unsigned long long)path_digest,ok?"PASS":"FAIL");
    if (census) {
        // Budget reservation precedes the access; the second real load retires
        // normally but cannot call C once the one-attempt quota is spent.
        wp4_ext_trial::path_attempts_left=1;wp4_ext_trial::path_window_left=4;
        const unsigned before=wp4_fx_calls;
        wp4_fx_path_model=false;
        ok=run(0,from+0x64,0x800000u)&&ok;
        ok=run(0,from+0x64,0x800000u)&&ok;
        ok=wp4_fx_calls==before+1 && !wp4_ext_trial::path_attempts_left && ok;
        wp4_ext_trial::path_attempts_left=20;wp4_ext_trial::path_window_left=1;
        const unsigned window_calls=wp4_fx_calls;
        ok=run(0,from+0x64,0x800000u)&&ok;
        ok=run(0,from+0x64,0x800000u)&&ok;
        ok=wp4_fx_calls==window_calls+1 && wp4_ext_trial::path_attempts_left==19 && ok;
        wp4_ext_trial::path_attempts_left=20;wp4_ext_trial::path_window_left=4;
        for (unsigned gate=0;gate<3;++gate) {
            bool *closed=gate==0?&wp4_ext_trial::active:gate==1?&wp4_ext_trial::context_open:&wp4_ext_trial::path_open;
            const unsigned n=wp4_fx_calls;*closed=false;
            ok=run(0,from+0x64,0x800000u)&&ok;*closed=true;
            ok=wp4_fx_calls==n && wp4_ext_trial::path_attempts_left==20 && wp4_ext_trial::path_window_left==4 && ok;
        }
        fprintf(stderr,"[JIT-WP4-PATH-WINDOW] inactive-budget-unchanged %s\n",ok?"PASS":"FAIL");
        ok=wp4_fx_bank(jit, regs,ram+0x30000,true)&&ok;
        const auto rec=wp4_fx_last;
        for (unsigned mutant=0;mutant<3;++mutant) {
            auto bad=rec;
            if (mutant==0) ++bad.generation;
            if (mutant==1) ++bad.pc_opcode;
            if (mutant==2) bad.site=reinterpret_cast<const uint32_t *>(UINTPTR_MAX-3u);
            const unsigned n=wp4_fx_refused;wp4_fx_replay(bad);
            ok=wp4_fx_refused==n+1 && ok;
        }
        if (const char *handler=getenv("NS_TEST_FAULT_HANDLER")) {
            if (!strcmp(handler,"1")) {
                wp4_ext_trial::path_attempts_left=1;wp4_ext_trial::path_window_left=4;
                const unsigned n=wp4_fx_refused;guarded=true;
                ok=run(1,first+0xfc,resume)&&ok;guarded=false;
                const bool fault_ok=real_traps==1 && wp4_fx_refused==n+1 &&
                    !wp4_ext_trial::path_attempts_left && wp4_fx_last_refusal==wp4_context_native::fault;
                fprintf(stderr,"[JIT-WP4-PATH-REAL-LOAD-FAULT] traps=%llu refusal=%x budget=%u %s\n",
                    (unsigned long long)real_traps,wp4_fx_last_refusal,wp4_ext_trial::path_attempts_left,fault_ok?"PASS":"FAIL");
                ok=fault_ok&&ok;
            }
        }
        fprintf(stderr,"[JIT-WP4-PATH-BOUNDS] callbacks=%u %s\n",wp4_fx_calls-initial_calls,ok?"PASS":"FAIL");
    }
    wp4_fx_path_model=false;wp4_ext_trial::path_open=old_path;
    wp4_ext_trial::path_attempts_left=old_total;wp4_ext_trial::path_window_left=old_window;
    wp4_native_sink=saved;wp4_native_fixture_drop=0;
    wp4_ext_trial::active=old_active;wp4_ext_trial::context_open=old_open;
    fprintf(stderr,"[JIT-WP4-CONTEXT-COUNTS] calls=%u refused=%u bad=%u %s\n",
        wp4_fx_calls,wp4_fx_refused,wp4_fx_bad,ok?"PASS":"FAIL");
    return ok;
#endif
}
