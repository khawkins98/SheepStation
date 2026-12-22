/* Private opcode fixture only. It owns synthetic RAM, no real guest/media. */
bool ppc_jit_aarch64_test_retry_tail_reuse(uint8_t *ram,size_t size,powerpc_registers *regs,ppc_jit_block *last)
{ JitCompilerState jit{};
    const uint32_t base=jit_ram_guest_base(ram);
    if(base>0x00f15924u || (uint64_t)base+size<0x00f15b00u)return false;
    auto put=[&](uint32_t pc,uint32_t op){auto *p=ram+pc-base;p[0]=op>>24;p[1]=op>>16;p[2]=op>>8;p[3]=op;};
    auto seed=[&](){ppc_jit_aarch64_flush();for(unsigned i=0;i<jit_retry_tail_count;++i)for(unsigned w=0;w<jit_retry_tail_shape[i].n;++w)put(jit_retry_tail_shape[i].pc+w*4u,jit_retry_tail_shape[i].words[w]);put(0x00f15940u,0x4e800020u);};
    auto compile=[&](uint32_t pc,ppc_jit_block &b){return ppc_jit_aarch64_compile(pc,ram,size,&b)&&b.code&&b.complete;};
    auto require=[](bool ok,const char *why){if(!ok)fprintf(stderr,"[JIT-RETRY-TAIL-SELFTEST] FAIL reason=%s\n",why);return ok;};
    for(unsigned i=0;i<jit_retry_tail_count;++i) {
        seed();const uint32_t pc=jit_retry_tail_shape[i].pc,caller=0x00f15a80u+i*4u;
        put(caller,0x48000000u|((pc-caller)&0x03fffffcu));ppc_jit_block a={},b={},c={};
        if(!require(compile(pc,a)&&compile(caller,c),"actual-compile"))return false;
        if(!require(a.n_insns==(int)jit_retry_tail_shape[i].n,"consumed-shape"))return false;
        if(jit_retry_tail_enabled) {
            if(!require(jit_retry_tail[i].entry&&jit_retry_tail[i].unchained,"positive-chain-free-capture"))return false;
            for(int k=0;k<chain_site_pool_next;++k)if(chain_site_pool[k].active &&
                (chain_site_pool[k].owner_code==a.code || chain_site_pool[k].target_pc==pc))return require(false,"no-outgoing-or-incoming-site");
        }
        // Exercise the real caller exit as well as the owner body. With reuse
        // enabled the caller dispatches; with it off an ordinary incoming chain
        // may execute the owner directly. Both paths must charge exactly once.
        auto *raw=(uint32_t*)(void*)regs;raw[PPCR_PC/4]=caller;
        const uint64_t call_total=ns_icount_state()->total;
        const uint64_t call_lane=ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT];
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)c.code, regs);
        const uint64_t first_charge=ns_icount_state()->total-call_total;
        if(jit_retry_tail_enabled && !require(raw[PPCR_PC/4]==pc &&
            (!ns_icount_armed() || first_charge==1),"caller-dispatch-single-charge"))return false;
        if(raw[PPCR_PC/4]==pc)ppc_jit_invoke((ppc_jit_entry_fn)(void *)a.code, regs);
        const uint64_t total_charge=ns_icount_state()->total-call_total;
        const uint64_t lane_charge=ns_icount_state()->lane[NS_VIRT_TICK_LANE_JIT]-call_lane;
        if(!require(!ns_icount_armed() || (total_charge==1+jit_retry_tail_shape[i].n && lane_charge==total_charge),"caller-plus-owner-exact-charge"))return false;
        fprintf(stderr,"[JIT-RETRY-TAIL-CALLER-ICOUNT] pc=%08x armed=%u first=%llu total=%llu lane=%llu expected=%u PASS\n",pc,ns_icount_armed(),(unsigned long long)first_charge,(unsigned long long)total_charge,(unsigned long long)lane_charge,1+jit_retry_tail_shape[i].n);
        const uint64_t attempts_before=jit_blocks_attempted,revives_before=jit_retry_tail_hits;
        const uint64_t generation_before=jit_cache_generation_load();
        struct timespec cpu_before={},cpu_after={};clock_gettime(CLOCK_THREAD_CPUTIME_ID,&cpu_before);
        for(unsigned cycle=0;cycle<10000;++cycle) {
            ppc_jit_invalidation_effect effect={};ppc_jit_aarch64_invalidate_range_profiled(0x00f15920u,0x00f15940u,&effect);
            if(!require(!ppc_jit_aarch64_has_block(pc)&&effect.blocks_invalidated==1,"normal-nullification"))return false;
            const size_t used=(uint8_t*)jit_cache_wp-jit_cache_base;const uint64_t hits=jit_retry_tail_hits;
            if(!require(compile(pc,b),"actual-recompile"))return false;
            if(!require(jit_retry_tail_enabled?(b.code==a.code&&jit_retry_tail_hits==hits+1&&used==(size_t)((uint8_t*)jit_cache_wp-jit_cache_base)):(b.code!=a.code&&jit_retry_tail_hits==hits),"revive-or-fresh-control"))return false;
            auto *dynamic=(uint32_t*)(void*)regs;
            dynamic[PPCR_PC/4]=pc;dynamic[PPCR_GPR(17)/4]=0x12345678u^cycle;
            dynamic[PPCR_GPR(25)/4]=0x00f15af0u;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
            a=b;
        }
        clock_gettime(CLOCK_THREAD_CPUTIME_ID,&cpu_after);
        const uint64_t constructed=jit_blocks_attempted-attempts_before,revived=jit_retry_tail_hits-revives_before;
        if(!require(generation_before==jit_cache_generation_load() && constructed==(jit_retry_tail_enabled?0u:10000u) && revived==(jit_retry_tail_enabled?10000u:0u),"fixed-repetition-constructor-count"))return false;
        const uint64_t cpu_ns=(cpu_after.tv_sec-cpu_before.tv_sec)*1000000000ull+cpu_after.tv_nsec-cpu_before.tv_nsec;
        fprintf(stderr,"[JIT-RETRY-TAIL-REPEAT] pc=%08x iterations=10000 constructors=%llu revived=%llu native_executions=10000 thread_cpu_ns=%llu generation_stable=1\n",pc,(unsigned long long)constructed,(unsigned long long)revived,(unsigned long long)cpu_ns);
        if(jit_retry_tail_enabled)for(unsigned mutation=0;mutation<16;++mutation) {
            seed();if(!compile(pc,a))return false;ppc_jit_aarch64_invalidate_range(0x00f15920u,0x00f15940u);
            if(!require(jit_retry_tail[i].dormant,"negative-dormant"))return false;
            auto &v=jit_retry_tail[i];
            switch(mutation) {
            case 0:put(pc,0x60000000u);break;
            case 1:put(pc+(jit_retry_tail_shape[i].n-1)*4u,0x60000000u);break;
            case 2:++v.context.generation;break;case 3:v.context.activation=!v.context.activation;break;
            case 4:++v.ram;break;case 5:--v.ram_size;break;case 6:v.unchained=false;break;
            case 7:v.entry=nullptr;break;case 8:v.context.shadow^=1;break;case 9:v.context.emu_base^=0x1000;break;
            case 10:v.context.logging=!v.context.logging;break;case 11:v.entry->n_insns=0;break;
            case 12:v.context.routing=!v.context.routing;break;
            case 13:{const jit_compile_policy canonical={true,false,false};jit_compile_policy_scope scope(&canonical);if(!require(!jit_retry_tail_revive(pc,ram,size,&b),"canonical-refusal"))return false;break;}
            case 14:jit_bc_metadata_rollover();break;case 15:jit_bc_invalidate_pc(pc);break;
            }
            const auto hits=jit_retry_tail_hits;
            if(!require(compile(pc,b)&&b.code!=a.code&&jit_retry_tail_hits==hits,"dependency-refusal"))return false;
        }
        if(jit_retry_tail_enabled) {
            // A changed first source word must execute its new instruction,
            // not merely allocate another pointer while reusing old bytes.
            seed();if(!compile(pc,a))return false;
            ppc_jit_aarch64_invalidate_range(0x00f15920u,0x00f15940u);
            put(pc,0x3b80004du); // li r28,77 (actual changed instruction)
            put(pc+4u,0x4e800020u); // Stop before a later original leader overwrites r28.
            if(!compile(pc,b))return false;
            auto *changed=(uint32_t*)(void*)regs;changed[PPCR_GPR(28)/4]=0;changed[PPCR_PC/4]=pc;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)b.code, regs);
            if(!require(b.code!=a.code&&changed[PPCR_GPR(28)/4]==77,"changed-word-native-effect"))return false;
            seed();if(!compile(pc,a))return false;
            {jit_chain_owner_compile_scope owner(pc,a.code);if(!record_chain_site(pc+0x100u,a.code))return false;}
            if(!require(!jit_retry_tail[i].entry,"late-outgoing-revokes"))return false;
            seed();put(caller,0x48000000u|((pc-caller)&0x03fffffcu));
            if(!compile(caller,c))return false;
            const int prior=chain_site_pool_limit;chain_site_pool_limit=1;
            {jit_chain_owner_compile_scope owner(caller,c.code);
             if(!record_chain_site(pc+0x100u,c.code))return false;}
            if(!compile(pc,a))return false;
            const auto drops=chain_sites_dropped;
            {jit_chain_owner_compile_scope owner(pc,a.code);record_chain_site(pc+0x100u,a.code);}
            chain_site_pool_limit=prior;
            if(!require(!jit_retry_tail[i].entry&&chain_sites_dropped==drops+1,"positive-late-outgoing-drop-revokes"))return false;
            seed();if(!compile(pc,a))return false;ppc_jit_aarch64_invalidate_range(pc,pc+4u);
            if(!require(!jit_retry_tail[i].entry,"other-invalidation-range-refusal"))return false;
            seed();if(!compile(pc,a))return false;ppc_jit_aarch64_flush();
            if(!require(!jit_retry_tail[i].entry,"full-flush-refusal"))return false;
        }
        fprintf(stderr,"[JIT-RETRY-TAIL-SELFTEST] leader=%08x words=%u arm=%u lifecycle=PASS caller=%s\n",pc,jit_retry_tail_shape[i].n,jit_retry_tail_enabled,jit_retry_tail_enabled?"PASS":"UNRUN");
    }
    if(jit_retry_tail_enabled) {
        // #2927: a table whose length disagrees with the compiled block must be VISIBLE
        // (shape_miss), not a silent loss of reuse. Swap in the other table for one compile.
        const JitRetryTailShape *saved_shape=jit_retry_tail_shape;const unsigned saved_count=jit_retry_tail_count;
        jit_retry_tail_shape=saved_shape==JIT_RETRY_TAIL_NATIVE_SPRG?JIT_RETRY_TAIL_BRIDGED_SPRG:JIT_RETRY_TAIL_NATIVE_SPRG;
        jit_retry_tail_count=saved_shape==JIT_RETRY_TAIL_NATIVE_SPRG?4u:2u;
        const uint64_t misses=jit_retry_tail_shape_misses,captures=jit_retry_tail_captures;
        seed();ppc_jit_block w={};const bool built=compile(0x00f15928u,w);
        jit_retry_tail_shape=saved_shape;jit_retry_tail_count=saved_count;
        if(!require(built&&jit_retry_tail_shape_misses==misses+1&&jit_retry_tail_captures==captures,"shape-miss-visible"))return false;
        jit_retry_tail_shape_misses=misses;   // fixture-made miss; keep the exit line about real ones
        ppc_jit_aarch64_flush();
        fprintf(stderr,"[JIT-RETRY-TAIL-SELFTEST] shape-miss=PASS\n");
    }
    if(jit_phase_ledger_enabled) {
        fprintf(stderr,"[JIT-RETRY-TAIL-PHASE-TEST] enter snapshot_bytes=%zu\n",sizeof(jit_phase_snapshot));
        seed();for(unsigned i=0;i<jit_retry_tail_count;++i)if(!compile(jit_retry_tail_shape[i].pc,last[i]))return false;
        // Deliberate live work before START must not enter the frozen interval.
        ppc_jit_aarch64_invalidate_range(0x00f15920u,0x00f15940u);
        for(unsigned i=0;i<jit_retry_tail_count;++i)if(!compile(jit_retry_tail_shape[i].pc,last[i]))return false;
        fprintf(stderr,"[JIT-RETRY-TAIL-PHASE-TEST] seeded outside done\n");
        uint64_t start_epoch=0,stop_epoch=0;
        if(!require(ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START,&start_epoch),"phase-start-request"))return false;
        if(!require(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START,nullptr),"pending-request-not-overwritten"))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        uint64_t requested=0,applied=0;int state=0;
        ppc_jit_aarch64_profile_phase_status(&requested,&applied,&state,nullptr);
        if(!require(requested==start_epoch && applied==start_epoch && state==1,"actual-start-ack"))return false;
        char active_json[4096];jit_retry_tail_phase_json(jit_phase_frozen,state,active_json,sizeof(active_json));
        if(!require(strstr(active_json,"\"qualified\":false"),"active-unqualified"))return false;
        ppc_jit_aarch64_invalidate_range(0x00f15920u,0x00f15940u);
        for(unsigned i=0;i<jit_retry_tail_count;++i) {
            if(!compile(jit_retry_tail_shape[i].pc,last[i]))return false;
            auto *raw=(uint32_t*)(void*)regs;raw[PPCR_PC/4]=jit_retry_tail_shape[i].pc;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)last[i].code, regs);
        }
        // Stale-context refusal followed by a genuine fresh constructor.
        if(jit_retry_tail_enabled)for(auto &v:jit_retry_tail)v.context.generation^=1;
        ppc_jit_aarch64_invalidate_range(0x00f15920u,0x00f15940u);
        for(unsigned i=0;i<jit_retry_tail_count;++i)if(!compile(jit_retry_tail_shape[i].pc,last[i]))return false;
        if(!require(ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_STOP,&stop_epoch),"phase-stop-request"))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        const jit_phase_snapshot frozen=jit_phase_frozen;
        if(!require(stop_epoch==start_epoch+1 && frozen.epoch==stop_epoch,"phase-epoch"))return false;
        for(unsigned i=0;i<jit_retry_tail_count;++i) {
            const auto &a=frozen.retry_tail_start;const auto &b=frozen.retry_tail_end;
            if(!require(b.constructors[i]-a.constructors[i]==(jit_retry_tail_enabled?1u:2u) && b.revived[i]-a.revived[i]==(jit_retry_tail_enabled?1u:0u) && b.refused[i]-a.refused[i]==(jit_retry_tail_enabled?1u:0u),"phase-positive-and-outside-exclusion"))return false;
        }
        char before[4096],after[4096];jit_retry_tail_phase_json(frozen,2,before,sizeof(before));
        fprintf(stderr,"[JIT-RETRY-TAIL-PHASE] %s\n",before);
        char rpc_json[16384];ppc_jit_aarch64_profile_phase_get_json(rpc_json,sizeof(rpc_json),0);
        fprintf(stderr,"[JIT-RETRY-TAIL-PHASE-RPC] %s\n",rpc_json);
        seed();for(unsigned i=0;i<jit_retry_tail_count;++i)if(!compile(jit_retry_tail_shape[i].pc,last[i]))return false;
        jit_retry_tail_phase_json(jit_phase_frozen,2,after,sizeof(after));
        if(!require(!strcmp(before,after),"frozen-immutable-after-work-and-flush"))return false;
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START,&start_epoch))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_STOP,&stop_epoch))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        if(!require(stop_epoch==frozen.epoch+2 && jit_phase_frozen.epoch==stop_epoch && jit_phase_frozen.retry_tail_end.constructors[0]==jit_phase_frozen.retry_tail_start.constructors[0],"second-epoch-empty"))return false;
        const auto totals=jit_retry_tail_total;
        jit_retry_tail_total.constructors[0]=UINT64_MAX;
        jit_retry_tail_note(jit_retry_tail_total.constructors,0);
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START,&start_epoch))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_STOP,&stop_epoch))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        jit_retry_tail_phase_json(jit_phase_frozen,2,after,sizeof(after));
        if(!require(strstr(after,"\"qualified\":false") && strstr(after,"\"saturated\":true"),"saturation-unqualified"))return false;
        jit_retry_tail_total=totals;
        fprintf(stderr,"[JIT-RETRY-TAIL-PHASE-SELFTEST] PASS start-stop-native-hit outside-excluded frozen-immutable epoch-bound saturation-refused\n");
    }
    // Positive ordinary chaining outside the four retained leaders must still
    // execute directly and be restored by invalidation. This catches an
    // accidental global no-chain policy when the exact optimization defaults on.
    seed();
    const uint32_t ordinary=0x00f15a00u, ordinary_caller=0x00f15a40u;
    put(ordinary,0x3b60005bu);put(ordinary+4,0x4e800020u); // li r27,91; blr
    put(ordinary_caller,0x48000000u|((ordinary-ordinary_caller)&0x03fffffcu));
    ppc_jit_block target={},caller_block={},replacement={};
    if(!require(compile(ordinary,target)&&compile(ordinary_caller,caller_block),"outside-compile"))return false;
    bool incoming=false;
    for(int k=0;k<chain_site_pool_next;++k)
        incoming |= chain_site_pool[k].active && chain_site_pool[k].owner_code==caller_block.code && chain_site_pool[k].target_pc==ordinary;
    if(!require(incoming,"outside-positive-chain"))return false;
    auto *outside=(uint32_t*)(void*)regs;
    outside[PPCR_PC/4]=ordinary_caller;outside[PPCR_LR/4]=0x00f15af0u;outside[PPCR_GPR(27)/4]=0;
    ppc_jit_invoke((ppc_jit_entry_fn)(void *)caller_block.code, regs);
    if(!require(outside[PPCR_GPR(27)/4]==91 && outside[PPCR_PC/4]==0x00f15af0u,"outside-native-direct-chain"))return false;
    ppc_jit_invalidation_effect ordinary_effect={};
    ppc_jit_aarch64_invalidate_range_profiled(ordinary,ordinary+8,&ordinary_effect);
    if(!require(ordinary_effect.chains_reverted>=1 && !ppc_jit_aarch64_has_block(ordinary),"outside-chain-restoration"))return false;
    put(ordinary,0x3b60006du); // changed li r27,109 must reach the actual CPU
    if(!require(compile(ordinary,replacement)&&replacement.code!=target.code,"outside-fresh-body"))return false;
    outside[PPCR_PC/4]=ordinary_caller;outside[PPCR_GPR(27)/4]=0;
    ppc_jit_invoke((ppc_jit_entry_fn)(void *)caller_block.code, regs);
    if(!require(outside[PPCR_GPR(27)/4]==109 && outside[PPCR_PC/4]==0x00f15af0u,"outside-repatched-native-effect"))return false;
    fprintf(stderr,"[JIT-RETRY-TAIL-OUTSIDE] PASS native-chain restored changed-target\n");
    seed();for(unsigned i=0;i<jit_retry_tail_count;++i)if(!compile(jit_retry_tail_shape[i].pc,last[i]))return false;
    return true;
}
