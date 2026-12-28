#include "ppc-jit-internal.h"

#ifdef __aarch64__
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "../../../../guest_data_mmu_live_platform.h"
#endif
#include "retry-tail-fixture.inc"
#include "content-reuse-fixture.inc"
#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "xl-cross-chain-fixture.inc"   /* #2871 perf3 */
#include "chain-veneer-fixture.inc"   /* #275 NS_JIT_CHAIN_VENEER */
#include "xl-high-va-handoff-fixture.inc"   /* NS_TEST_JIT_XL_HIGH_VA_HANDOFF */
#include "xlate-fast-hit-fixture.inc"   /* #3174 WP6 */
#include "xlate-stwcx-fixture.inc"      /* Wave 2 2A: stwcx. XLATE slow-exit + RO fault + CR0 */
#include "ea-wrap-fixture.inc"          /* #3730 32-bit EA wrap across 2^32 */
#include "cpu/ppc/ppc-registers.hpp"
#include "rev-cancel-fixture.inc"       /* Track B3 scalar lwz+stw REV cancellation */
#include "same-page-ebb-fixture.inc"    /* Track 3.3 Same-Page EBB fixture */
#include "ras-edge-fixture.inc"         /* #36 Wave 2 Ptolemy ras-jit.c edge tests */
#include "xlate-straddle-fixture.inc"   /* Round 3 Track 3.4 NS_JIT_XLATE_STRADDLE fixture */
#include "self-loop-sink-cr-mem-fixture.inc" /* Round 3 Track 3.2 NS_JIT_SELF_LOOP_SINK_CR_MEM fixture */
#endif
#include "indirect-fallthrough-fixture.inc"   /* #2927 C4 stage 1 */
#include "flush-wake-fixture.inc"   /* #2967 */
#include "flush-gap-fixture.inc"   /* #2967 NS_JIT_FLUSH_GAP_CENSUS */
#include "terminal-unwind-poll-fixture.inc"   /* #2975 */
#include "wp4-context-native-fixture.inc"
#include "installer-psn-fix-fixture.inc"   /* #3245 */
#include "indirect-lookup-fixture.inc"   /* #2927 C4 stage 2 */
#include "guest-clock-latch-fixture.inc"   /* #2927 C4 step 3a */
#include "arena-lookup-fixture.inc"   /* #2927 C4 stage 3b */
#include "guest-cycle-sampler-fixture.inc"   /* #3040 sampler + r24 span fixture */
/* Asset-free native lifecycle fixture. Only the explicit NS_TEST_HEX caller
 * supplies this private low RAM mapping; no guest launch or live RAM is used. */
bool ppc_jit_aarch64_test_retry_sc_reuse(uint8_t *ram, size_t size,
                                       powerpc_registers *regs, ppc_jit_block *last,
                                       ppc_jit_block *last_caller)
{ JitCompilerState jit{};
    const uint32_t pc = JIT_RETRY_SC_PC, caller = pc - 0x40u;
    const uint32_t base = jit_ram_guest_base(ram);
    if (base > caller || (uint64_t)pc + 12u > (uint64_t)base + size) return false;
    auto put = [&](uint32_t at, uint32_t word) {
        uint8_t *p = ram + at - base;
        p[0] = word >> 24; p[1] = word >> 16; p[2] = word >> 8; p[3] = word;
    };
    auto compile = [&](uint32_t at, ppc_jit_block &b) {
        return ppc_jit_aarch64_compile(at, ram, size, &b) && b.code && b.complete;
    };
    auto require = [](bool ok, const char *phase) {
        if (!ok) fprintf(stderr, "[JIT-RETRY-SC-SELFTEST] FAIL phase=%s\n", phase);
        return ok;
    };
    auto seed = [&]() {
        ppc_jit_aarch64_flush();
        put(pc, JIT_RETRY_SC_WORDS[0]); put(pc + 4, JIT_RETRY_SC_WORDS[1]);
        put(pc + 8, 0x4e800020u);
        put(caller, 0x48000000u | ((pc - caller) & 0x03fffffcu));
    };
    // Both compile-time chaining and deferred backpatch must be reverted before
    // a miss can revive the target; invoking the caller proves the actual LDP.
    for (int order = 0; order < 2; ++order) {
        seed();
        ppc_jit_block target = {}, source = {}, revived = {};
        if (!require(order ? (compile(pc,target) && compile(caller,source)) :
                             (compile(caller,source) && compile(pc,target)), "compile")) return false;
        uint64_t sites = 0;
        for (int i=0; i<chain_site_pool_next; ++i)
            if (chain_site_pool[i].active && chain_site_pool[i].owner_code == target.code) sites++;
        if (!require(target.n_insns == 2 && sites == 0 &&
                     (!jit_retry_sc_enabled || jit_retry_sc.entry), "positive-unchained")) return false;
        uint64_t incoming = 0, patched = 0;
        for (int i=0; i<chain_site_pool_next; ++i) {
            const auto &site = chain_site_pool[i];
            if (site.active && site.target_pc == pc) {
                incoming++; patched += site.patched;
            }
        }
        if (!require(jit_retry_sc_incoming_dispatch ? (incoming == 0 && patched == 0) :
                     (incoming == 1 && patched == 1), "incoming-edge-policy")) return false;
        if (jit_retry_sc_incoming_dispatch) {
            uint32_t *raw = (uint32_t *)(void *)regs;
            raw[PPCR_GPR(0)/4] = 0x12345678u; raw[PPCR_PC/4] = caller;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)source.code, regs);
            if (!require(raw[PPCR_PC/4] == pc && raw[PPCR_GPR(0)/4] == 0x12345678u,
                         "live-target-native-dispatch")) return false;
        }
        for (int cycle=0; cycle<3; ++cycle) {
            ppc_jit_invalidation_effect effect = {};
            ppc_jit_aarch64_invalidate_range_profiled(pc + 4u, pc + 8u, &effect);
            if (!require(!ppc_jit_aarch64_has_block(pc) && effect.blocks_invalidated == 1 &&
                         effect.chains_reverted == (jit_retry_sc_incoming_dispatch ? 0u : 1u), "invalidated-not-live")) return false;
            uint32_t *raw = (uint32_t *)(void *)regs;
            raw[PPCR_GPR(0)/4] = 0x12345678u;
            raw[PPCR_PC/4] = caller;
            ppc_jit_invoke((ppc_jit_entry_fn)(void *)source.code, regs);
            if (!require(raw[PPCR_PC/4] == pc && raw[PPCR_GPR(0)/4] == 0x12345678u,
                         "incoming-restored-native")) return false;
            const size_t used = (uint8_t *)jit_cache_wp - jit_cache_base;
            const uint64_t before = jit_retry_sc_hits;
            if (!require(compile(pc,revived), "republish")) return false;
            if (!require(jit_retry_sc_enabled ?
                         (revived.code == target.code && jit_retry_sc_hits == before + 1 &&
                          used == (size_t)((uint8_t *)jit_cache_wp - jit_cache_base)) :
                         (revived.code != target.code && jit_retry_sc_hits == before),
                         "same-body-no-emission")) return false;
            target = revived;
        }
    }
    if (jit_retry_sc_enabled) {
        // No synthetically asserted metadata may bypass a mismatch. Change
        // each dependency after real invalidation, then demand fresh emission.
        for (int mutation=0; mutation<13; ++mutation) {
            seed(); ppc_jit_block a = {}, b = {};
            if (!require(compile(pc,a), "negative-compile")) return false;
            ppc_jit_aarch64_invalidate_range(pc+4u,pc+8u);
            if (!require(jit_retry_sc.dormant, "negative-dormant")) return false;
            switch (mutation) {
            case 0: put(pc, 0x3800fffcu); break; // first source word
            case 1: put(pc+4u, 0x60000000u); break; // interior SC becomes nop
            case 2: jit_retry_sc.context.generation++; break;
            case 3: jit_retry_sc.context.activation = !jit_retry_sc.context.activation; break;
            case 4: jit_retry_sc.ram++; break;
            case 5: jit_retry_sc.ram_size--; break;
            case 6: jit_retry_sc.unchained = false; break;
            case 7: jit_retry_sc.entry = NULL; break;
            case 8: jit_retry_sc.context.shadow ^= 1; break;
            case 9: jit_retry_sc.context.emu_base ^= 0x1000; break;
            case 10: jit_retry_sc.context.logging = !jit_retry_sc.context.logging; break;
            case 11: jit_retry_sc.entry->n_insns = 1; break;
            case 12: jit_retry_sc.context.incoming_dispatch = !jit_retry_sc.context.incoming_dispatch; break;
            }
            const uint64_t hits = jit_retry_sc_hits;
            if (!require(compile(pc,b) && b.code != a.code && jit_retry_sc_hits == hits,
                         "dependency-refusal")) return false;
        }
        // Registering an actual outgoing site against the certified native
        // owner revokes the receipt before the site can become live. This is a
        // future-emitter negative control, not an inferred zero from incoming
        // reversion counts. No generated word is patched in this control.
        seed(); ppc_jit_block edge_owner = {};
        if (!compile(pc,edge_owner)) return false;
        { jit_chain_owner_compile_scope owner(pc,edge_owner.code);
          if (!record_chain_site(pc+0x100u,edge_owner.code)) return false; }
        if (!require(!jit_retry_sc.entry, "new-outgoing-owner-refusal")) return false;
        seed();
        put(pc+0x100u,JIT_RETRY_SC_WORDS[0]);
        put(pc+0x104u,JIT_RETRY_SC_WORDS[1]);
        ppc_jit_block other = {};
        if (!require(compile(pc+0x100u,other) && !jit_retry_sc.entry,
                     "other-leader-refusal")) return false;
        // Mutation before invalidation must not even create dormant storage.
        seed(); ppc_jit_block a = {}, b = {};
        if (!compile(pc,a)) return false;
        put(pc+4u,0x60000000u);
        ppc_jit_aarch64_invalidate_range(pc+4u,pc+8u);
        if (!require(!jit_retry_sc.entry && compile(pc,b) && b.code != a.code,
                     "changed-before-retirement")) return false;
        // The canonical namespace cannot consume or mint the ordinary receipt.
        seed(); if (!compile(pc,a)) return false;
        ppc_jit_aarch64_invalidate_range(pc,pc+8u);
        { const jit_compile_policy canonical = {true,false,false};
          jit_compile_policy_scope scope(&canonical);
          if (!require(!jit_retry_sc_revive(pc,ram,size,&b), "canonical-refusal")) return false; }
        // Metadata-only rollover retains native storage but must lose the receipt.
        seed(); if (!compile(pc,a)) return false;
        ppc_jit_aarch64_invalidate_range(pc,pc+8u);
        jit_bc_metadata_rollover();
        if (!require(!jit_retry_sc.entry && compile(pc,b) && b.code != a.code,
                     "metadata-rollover")) return false;
        seed(); if (!compile(pc,a)) return false;
        ppc_jit_aarch64_invalidate_range(pc,pc+8u);
        jit_bc_invalidate_pc(pc);
        if (!require(!jit_retry_sc.entry && compile(pc,b) && b.code != a.code,
                     "unlink-incarnation")) return false;
        seed(); if (!compile(pc,a)) return false;
        ppc_jit_aarch64_invalidate_range(pc,pc+8u);
        ppc_jit_aarch64_flush();
        if (!require(!jit_retry_sc.entry, "full-flush")) return false;
        // A dynamic source-view change is a refusal even if bytes agree.
        seed(); if (!compile(pc,a)) return false;
        ppc_jit_aarch64_invalidate_range(pc,pc+8u);
        const uint32_t old_s1 = ns_s1_jit_mode; ns_s1_jit_mode = 1;
        const bool rejected = !jit_retry_sc_revive(pc,ram,size,&b);
        ns_s1_jit_mode = old_s1;
        if (!require(rejected && !jit_retry_sc.entry, "alias-view-refusal")) return false;
    }
    if (jit_retry_sc_incoming_dispatch) {
        // Produce a genuine pending native epilogue under the ordinary policy,
        // then restore the experiment before publishing its target. This private
        // fixture-only toggle exercises the publication guard independently of
        // emission suppression; runtime policy is latched before code exists.
        seed(); ppc_jit_block source = {}, target = {};
        jit_retry_sc_incoming_dispatch = false;
        const bool source_ok = compile(caller,source);
        jit_retry_sc_incoming_dispatch = true;
        if (!require(source_ok && compile(pc,target), "pending-publication")) return false;
        uint64_t pending = 0;
        for (int i=0; i<chain_site_pool_next; ++i) {
            const auto &site = chain_site_pool[i];
            if (site.active && site.target_pc == pc) {
                if (!require(!site.patched, "pending-still-dispatch")) return false;
                pending++;
            }
        }
        if (!require(pending == 1, "pending-real-site")) return false;
        uint32_t *raw = (uint32_t *)(void *)regs;
        raw[PPCR_GPR(0)/4] = 0x12345678u; raw[PPCR_PC/4] = caller;
        ppc_jit_invoke((ppc_jit_entry_fn)(void *)source.code, regs);
        if (!require(raw[PPCR_PC/4] == pc && raw[PPCR_GPR(0)/4] == 0x12345678u,
                     "pending-native-dispatch")) return false;
        ppc_jit_invalidation_effect effect = {};
        ppc_jit_aarch64_invalidate_range_profiled(pc,pc+8u,&effect);
        if (!require(effect.blocks_invalidated == 1 && effect.chains_reverted == 0,
                     "pending-invalidation-honored")) return false;
        // A distinct target must still acquire and lose a real incoming edge.
        seed(); const uint32_t other = pc+0x100u;
        put(other,JIT_RETRY_SC_WORDS[0]); put(other+4u,JIT_RETRY_SC_WORDS[1]);
        put(caller,0x48000000u | ((other-caller)&0x03fffffcu));
        if (!require(compile(caller,source) && compile(other,target), "other-target-compile")) return false;
        effect = {};
        ppc_jit_aarch64_invalidate_range_profiled(other,other+8u,&effect);
        if (!require(effect.blocks_invalidated == 1 && effect.chains_reverted == 1,
                     "other-target-chain-unaffected")) return false;
    }
    if(jit_phase_ledger_enabled) {
        seed();ppc_jit_block body={};if(!compile(pc,body))return false;
        // Work outside START is intentionally present and must be excluded.
        uint64_t se=0,ee=0;
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START,&se))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        char active[1024];jit_retry_sc_phase_json(jit_phase_frozen,1,active,sizeof(active));
        if(!require(strstr(active,"\"constructors\":null"),"active-not-zero"))return false;
        ppc_jit_aarch64_invalidate_range(pc+4,pc+8);
        if(!compile(pc,body))return false;
        // Actual changed source forces a fresh constructor outside the exact
        // two-word count; restoring both words then compiles the exact body.
        ppc_jit_aarch64_invalidate_range(pc,pc+8);put(pc,0x3800fffcu);
        if(!compile(pc,body))return false;
        ppc_jit_aarch64_invalidate_range(pc,pc+8);put(pc,JIT_RETRY_SC_WORDS[0]);
        if(!compile(pc,body))return false;
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_STOP,&ee))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        const auto frozen=jit_phase_frozen;const auto &a=frozen.retry_sc_start;const auto &b=frozen.retry_sc_end;
        fprintf(stderr,"[JIT-RETRY-SC-PHASE-ACTUAL] constructors=%llu revived=%llu refused=%llu\n",(unsigned long long)(b.constructors-a.constructors),(unsigned long long)(b.revived-a.revived),(unsigned long long)(b.refused-a.refused));
        if(!require(ee==se+1 && frozen.epoch==ee &&
            b.constructors-a.constructors==(jit_retry_sc_enabled?1u:2u) &&
            b.revived-a.revived==(jit_retry_sc_enabled?1u:0u) &&
            b.refused-a.refused==(jit_retry_sc_enabled?2u:0u),"phase-actual-counts"))return false;
        char before[1024],after[1024];jit_retry_sc_phase_json(frozen,2,before,sizeof(before));
        fprintf(stderr,"[JIT-RETRY-SC-PHASE] %s\n",before);
        char rpc[16384];ppc_jit_aarch64_profile_phase_get_json(rpc,sizeof(rpc),0);
        fprintf(stderr,"[JIT-RETRY-SC-PHASE-RPC] %s\n",rpc);
        seed();if(!compile(pc,body))return false;
        jit_retry_sc_phase_json(jit_phase_frozen,2,after,sizeof(after));
        if(!require(!strcmp(before,after),"phase-frozen-after-flush"))return false;
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START,&se))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_STOP,&ee))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        if(!require(jit_phase_frozen.retry_sc_end.constructors==jit_phase_frozen.retry_sc_start.constructors,"second-epoch-empty"))return false;
        auto totals=jit_retry_sc_total; jit_retry_sc_total.constructors=UINT64_MAX;
        jit_retry_sc_note(jit_retry_sc_total.constructors);
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_START,&se))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        if(!ppc_jit_aarch64_profile_phase_request(PPC_JIT_PROFILE_PHASE_STOP,&ee))return false;
        ppc_jit_aarch64_profile_phase_apply_pending();
        jit_retry_sc_phase_json(jit_phase_frozen,2,after,sizeof(after));
        if(!require(strstr(after,"\"qualified\":false") && strstr(after,"\"constructors\":null"),"saturation-unmeasured"))return false;
        jit_retry_sc_total=totals;
        fprintf(stderr,"[JIT-RETRY-SC-PHASE-SELFTEST] PASS outside-excluded active-refused frozen-immutable second-epoch saturation-refused\n");
    }
    seed(); ppc_jit_block original = {};
    if (!compile(pc,original)) return false;
    ppc_jit_aarch64_invalidate_range(pc+4u,pc+8u);
    if (!compile(pc,*last) || !compile(caller,*last_caller)) return false;
    fprintf(stderr, "[JIT-RETRY-SC-INCOMING-SELFTEST] arm=%u target_insns=%d "
            "caller_native=PASS pending_guard=%s other_target=%s\n",
            jit_retry_sc_incoming_dispatch, last->n_insns,
            jit_retry_sc_incoming_dispatch ? "PASS" : "UNRUN",
            jit_retry_sc_incoming_dispatch ? "PASS" : "UNRUN");
    fprintf(stderr, "[JIT-RETRY-SC-SELFTEST] lifecycle=PASS arm=%u reused=%llu "
            "source=3800fffd,44000002 outgoing=0 body_bytes=%zu\n", jit_retry_sc_enabled,
            (unsigned long long)jit_retry_sc_hits, last->code_size);
    return true;
}


#if defined(SHEEPSHAVER) && !defined(PPC_JIT_STANDALONE_HARNESS)

/* Finite host compile-only control. The caller is the declared opcode harness;
 * canonical calls retain its real execute scope/session. Nothing here executes
 * generated code. Interior logical bounds/canaries stay in the actual allocation. */
static int bound_fixture_route=0,bound_fixture_shape=0,bound_fixture_case=0;
static const char *const bound_fixture_shapes[]={"scalar","vector","arithmetic",
    "lmw","stmw","lswi31","stswi31","lswi32","stswi32","lvx","lvxl","stvxl"};
static const uint32_t bound_fixture_words[]={0x90900000u,0x7c4119ceu,0x38c60001u,
    0xb8007ffcu,0xbc107ffcu,0x7c10fcaaU,0x7c10fdaaU,0x7c1004aaU,0x7c1005aaU,
    0x7c4118ceU,0x7c411aceU,0x7c411bceU};
static void bound_fixture_reject()
{
    fprintf(stderr,"BOUNDv1 REJECT native_calls=0\n");fflush(stderr);_exit(4);
}
int ppc_jit_routing_bound_mode()
{
    const char *e=getenv("NS_TEST_ROUTING_BOUND");
    if(!e)return 0;
    const char *routes[]={"legacy","canonical"},*shapes[]={"scalar","vector"},
        *cases[]={"exact","short","near","fresh"};
    int found=0;
    for(int r=0;r<2;++r)for(int s=0;s<2;++s)for(int c=0;c<4;++c){
        char expected[64];snprintf(expected,sizeof expected,"%s:%s:%s",routes[r],shapes[s],cases[c]);
        if(!strcmp(e,expected)){bound_fixture_route=r+1;bound_fixture_shape=s;bound_fixture_case=c;++found;}
    }
    if(!strcmp(e,"canonical:arithmetic:fresh")){
        bound_fixture_route=2;bound_fixture_shape=2;bound_fixture_case=3;found=1;
    }
    if(!strcmp(e,"canonical:arithmetic:byte")){
        bound_fixture_route=2;bound_fixture_shape=2;bound_fixture_case=5;found=1;
        bound_fixture_byte_limit=2048; // still strictly exceeds certified P1024
    }
    if(!strcmp(e,"legacy:lmw:continuation") || !strcmp(e,"legacy:stmw:continuation")){
        bound_fixture_route=1;bound_fixture_shape=!strcmp(e,"legacy:lmw:continuation")?3:4;
        bound_fixture_case=6;found=1;
    }
    for(unsigned s=3;s<sizeof(bound_fixture_words)/sizeof(bound_fixture_words[0]);++s)
        for(int c=0;c<4;++c){
            char expected[64];snprintf(expected,sizeof expected,"legacy:%s:%s",bound_fixture_shapes[s],cases[c]);
            if(!strcmp(e,expected)){bound_fixture_route=1;bound_fixture_shape=s;bound_fixture_case=c;++found;}
        }
    if(!strcmp(e,"legacy:scalar:identity") || !strcmp(e,"legacy:vector:identity")){
        bound_fixture_route=1;bound_fixture_shape=!strcmp(e,"legacy:vector:identity");
        bound_fixture_case=4;found=1;
    }
    if(found!=1 || !getenv("NS_TEST_HEX") ||
       strcmp(getenv("NS_TEST_HEX"),bound_fixture_route==2?"38a50001 18000001":"60000000") ||
       !getenv("NS_TEST_JIT") || strcmp(getenv("NS_TEST_JIT"),"1") ||
       !getenv("NS_USE_JIT") || strcmp(getenv("NS_USE_JIT"),"1"))bound_fixture_reject();
    const char *mmu=getenv("NS_TEST_INSTRUCTION_MMU");
    if((bound_fixture_route==2 && (!mmu||strcmp(mmu,"translated-success"))) ||
       (bound_fixture_route==1 && mmu))bound_fixture_reject();
    ppc_jit_routing_bound_canonical=bound_fixture_route==2;
    bound_fixture_probe_calls=0;bound_fixture_last_probe_pc=0;bound_fixture_byte_stopped=false;
    return bound_fixture_route;
}
uint32_t ppc_jit_routing_bound_word(){return bound_fixture_words[bound_fixture_shape];}
static bool bound_fixture_epilogue(const ppc_jit_block &block,uint32_t *value)
{
    bool valid=false;
    if(!block.code)return false;
    const uint32_t store_pc=0xb9000000u|((PPCR_PC/4u)<<10)|(RSTATE<<5);
    const uint32_t *end=(const uint32_t*)((uintptr_t)block.code+block.code_size);
    for(const uint32_t *p=block.code+2;p<end;++p){
        if(*p!=store_pc)continue;
        if((p[-1]&0xffe0001fu)==0xd2800000u){*value=(p[-1]>>5)&0xffffu;valid=true;}
        else if((p[-1]&0xffe0001fu)==0xf2a00000u && (p[-2]&0xffe0001fu)==0xd2800000u){
            *value=((p[-2]>>5)&0xffffu)|(((p[-1]>>5)&0xffffu)<<16);valid=true;
        }
    }
    return valid;
}
void ppc_jit_routing_bound_run(uint32_t pc,const uint8_t *ram,size_t size,
    newsheep::nkdr::internal::GuestInstructionJitLiveSession *session)
{ JitCompilerState jit{};
    using namespace newsheep::nkdr::internal;
    const int route=ppc_jit_routing_bound_mode();
    if(!route || (route==2)!=bool(session))bound_fixture_reject();
    if(bound_fixture_case==6){
        // Bound the real fetch helper's RAM extent, not a zero opcode (which
        // the legacy compiler deliberately counts). Reject any fallback alias.
        const uint32_t ram_base=jit_ram_guest_base(ram);
        const uint64_t source_end=uint64_t(pc)+512u*4u;
        if(pc<ram_base || source_end>UINT32_MAX || source_end<ram_base ||
           source_end-ram_base>size)bound_fixture_reject();
        size=(size_t)(source_end-ram_base);
        if(!jit_fetch_ptr((uint32_t)source_end-4,ram,size) ||
           jit_fetch_ptr((uint32_t)source_end,ram,size))bound_fixture_reject();
    }
    if(bound_fixture_case==4){
        const char *requested=getenv("NS_M18_TRACEDB_ROUTING");
        if(requested && strcmp(requested,"0"))bound_fixture_reject();
        unsetenv("NS_M18_TRACEDB_ROUTING");s_routing_gate=-1;
    }
    size_t available=0;if(!jit_compile_cache_available(&available))bound_fixture_reject();
    const uintptr_t base=(uintptr_t)jit_cache_base;
    const size_t actual_size=jit_cache_size,prefix=actual_size-available;
    const JitCompileEmissionPolicy emission_policy=jit_compile_emission_policy();
    const size_t reserve=emission_policy.reserve;
    if(!base || actual_size<prefix+reserve+256)bound_fixture_reject();
    size_t logical_size=bound_fixture_case==1?prefix+reserve-4:actual_size-256;
    jit_cache_size=logical_size;jit_cache_end=(uint32_t*)(base+logical_size);
    if(bound_fixture_case==0)jit_cache_wp=(uint32_t*)(base+logical_size-reserve);
    if(bound_fixture_case==2)jit_cache_wp=(uint32_t*)(base+logical_size-4);
    uint8_t *guard=(uint8_t*)(base+logical_size);
    jit_cache_begin_write();memset(guard,0xa5,256);jit_cache_end_write(guard,256);
    const uintptr_t initial=(uintptr_t)jit_cache_wp;
    const uint64_t before=jit_cache_generation_load();
    ppc_jit_block block={};unsigned status=0,finalize=~0u;
    if(session){
        const auto result=ppc_jit_aarch64_compile_canonical(pc,session);
        block=result.block;status=(unsigned)result.status;
        if(result.status==PpcJitAarch64CanonicalCompileStatus::Complete ||
           result.status==PpcJitAarch64CanonicalCompileStatus::AuthenticatedPrefix)
            finalize=(unsigned)guest_instruction_jit_live_finalize(session);
        else guest_instruction_jit_live_discard(session);
    }else status=ppc_jit_aarch64_compile(pc,ram,size,&block)?1:0;
    uintptr_t identity_first=0,identity_second=0;
    size_t identity_first_bytes=0,identity_second_bytes=0;
    int identity_first_n=0,identity_second_n=0;bool identity_equal=false;
    if(bound_fixture_case==4){
        if(!status || !block.code)bound_fixture_reject();
        identity_first=(uintptr_t)block.code;identity_first_n=block.n_insns;
        identity_first_bytes=(uintptr_t)jit_cache_wp-identity_first;
        uint8_t *copy=(uint8_t*)malloc(identity_first_bytes);
        if(!copy)bound_fixture_reject();
        memcpy(copy,block.code,identity_first_bytes);
        /* Same allocation/code address and stable ring pointers, not ASLR
         * normalization. Reset only this private diagnostic parse-once flag. */
        ppc_jit_aarch64_flush();
        setenv("NS_M18_TRACEDB_ROUTING","0",1);s_routing_gate=-1;
        block={};status=ppc_jit_aarch64_compile(pc,ram,size,&block)?1:0;
        identity_second=(uintptr_t)block.code;identity_second_n=block.n_insns;
        if(status && block.code)identity_second_bytes=(uintptr_t)jit_cache_wp-identity_second;
        identity_equal=identity_first==identity_second && identity_first_n==identity_second_n &&
            identity_first_bytes==identity_second_bytes &&
            !memcmp(copy,block.code,identity_first_bytes);
        free(copy);
    }
    bool canary=true;for(unsigned i=0;i<256;++i)canary=canary&&guard[i]==0xa5;
    uint32_t epilogue_pc=0;bool epilogue_valid=bound_fixture_epilogue(block,&epilogue_pc);
    const char *cases[]={"exact","short","near","fresh","identity","byte","continuation"};
    fprintf(stderr,"BOUNDv1 stage=compile-only route=%s shape=%s case=%s base=0x%llx actual_size=%zu logical_end=0x%llx prefix=%zu initial_wp=0x%llx code_start=0x%llx wp=0x%llx reserve=%zu source_pc=0x%08x n=%d bytes=%zu end_pc=0x%08x epilogue_valid=%u epilogue_pc=0x%08x status=%u finalize=%u canary=%u flush_before=%llu flush_after=%llu native_calls=0 logging=%u routing=%u limit=%d primary_regions=%d prehistory_regions=%d",
        route==2?"canonical":"legacy",bound_fixture_shapes[bound_fixture_shape],cases[bound_fixture_case],
        (unsigned long long)base,actual_size,(unsigned long long)(base+logical_size),prefix,
        (unsigned long long)initial,(unsigned long long)(uintptr_t)block.code,
        (unsigned long long)(uintptr_t)jit_cache_wp,reserve,pc,block.n_insns,
        block.code?(size_t)((uintptr_t)jit_cache_wp-(uintptr_t)block.code):0,
        block.ppc_end_pc,epilogue_valid,epilogue_pc,status,finalize,canary,(unsigned long long)before,
        (unsigned long long)jit_cache_generation_load(),emission_policy.logging,emission_policy.routing,
        emission_policy.instructions,s_arena_state==1?s_arena_region_count:0,
        s_arena_prehistory_state==1?s_arena_prehistory_region_count:0);
    fprintf(stderr," byte_limit=%zu iteration_bound=%zu compiled_opcode=0x%08x probe_calls=%u last_probe_pc=0x%08x byte_stopped=%u",
        jit_compile_byte_limit(reserve),JIT_COMPILE_ITERATION_BOUND,ppc_jit_routing_bound_word(),
        bound_fixture_probe_calls,bound_fixture_last_probe_pc,bound_fixture_byte_stopped);
    if(bound_fixture_case==4)fprintf(stderr,
        " identity_first=0x%llx identity_second=0x%llx identity_first_bytes=%zu identity_second_bytes=%zu identity_first_n=%d identity_second_n=%d identity_equal=%u",
        (unsigned long long)identity_first,(unsigned long long)identity_second,
        identity_first_bytes,identity_second_bytes,identity_first_n,identity_second_n,identity_equal);
    fprintf(stderr,"\n");
    if(bound_fixture_case==6){
        unsigned blocks=1,total=block.n_insns>0?(unsigned)block.n_insns:0;
        uint32_t cursor=block.ppc_end_pc;
        bool valid=status && canary && epilogue_valid && epilogue_pc==cursor &&
            total>0 && total<=512 && cursor==pc+total*4 && block.code_size<=reserve;
        while(valid && total<512 && blocks<512){
            ppc_jit_block next={};uint32_t decoded=0;
            const bool ok=ppc_jit_aarch64_compile(cursor,ram,size,&next);
            const bool decoded_ok=bound_fixture_epilogue(next,&decoded);
            bool guard_ok=true;for(unsigned i=0;i<256;++i)guard_ok=guard_ok&&guard[i]==0xa5;
            valid=ok && next.n_insns>0 && (unsigned)next.n_insns<=512-total &&
                next.ppc_start_pc==cursor && next.ppc_end_pc==cursor+4u*next.n_insns &&
                decoded_ok && decoded==next.ppc_end_pc && next.code_size<=reserve && guard_ok;
            fprintf(stderr,"BOUND-CONTv1 block=%u source_pc=0x%08x end_pc=0x%08x n=%d bytes=%zu epilogue_valid=%u epilogue_pc=0x%08x canary=%u valid=%u\n",
                blocks,cursor,next.ppc_end_pc,next.n_insns,next.code_size,decoded_ok,decoded,guard_ok,valid);
            if(valid){total+=next.n_insns;cursor=next.ppc_end_pc;++blocks;}
        }
        valid=valid && total==512 && cursor==pc+512u*4;
        fprintf(stderr,"BOUND-CONT-ENDv1 blocks=%u total=%u end_pc=0x%08x valid=%u native_calls=0\n",blocks,total,cursor,valid);
        fflush(stderr);_exit(valid?0:5);
    }
    fflush(stderr);_exit(canary?0:5);
}

#ifdef NS_MMIO_BACKPATCH
extern "C" uint64_t ns_test_dispatch_observe_settle(void);
/* #3161 end-to-end native access-PC + [JIT-FASTPATH] LIVE selftest
 * (NS_MMIO_THUNK_SELFTEST=access_pc).  Called from sheepshaver_glue.cpp after
 * MachineConfigInit() (so NS_JIT_MMIO_SITE_DIRECT=1 genuinely arms the guarded
 * direct route) and after the interpreter route check. */
bool ppc_jit_aarch64_test_access_pc(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
	MMIODevice fake = {
		"dev-ata", NULL, mmio_selftest_read, mmio_selftest_write, NULL
	};
	if (!MMIOBusRegister(mmio_selftest_base, 0x1000u, MMIO_TRAPPED, &fake)) {
		fprintf(stderr, "ACCESS-PC-SELFTEST: FAIL (MMIOBusRegister)\n");
		return false;
	}
	MMIOBusActivate();
	mmio_thunk_selftest_access_pc_lane(jit, true);
	(void)MMIOBusUnregisterLast(&fake);

	/* Settle g_dispatch_observe_mask with whatever diagnostic env vars are armed
	 * in this process (the caller arms all 5 #3161 device diagnostics), then drive
	 * >1,000,000 real taken bclr probes against a fake ROM target so the exit
	 * [JIT-FASTPATH] verdict evaluates LIVE vs OFF on real inline-cache traffic. */
	const uint64_t settled = ns_test_dispatch_observe_settle();
	const uint32_t ROMB = 0x50000000u, ROMSZ = 0x00400000u;
	uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
	if (!rom) {
		fprintf(stderr, "ACCESS-PC-SELFTEST: FAIL (calloc rom)\n");
		return false;
	}
	const uint32_t loop_pc = ROMB + 0x200u;
	auto put_be32 = [&](uint32_t at, uint32_t w) {
		uint8_t *p = rom + (at - ROMB);
		p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);  p[3] = (uint8_t)w;
	};
	put_be32(loop_pc + 0u, 0x3863FFFFu); /* addi r3, r3, -1 */
	put_be32(loop_pc + 4u, 0x2C030000u); /* cmpwi r3, 0 */
	put_be32(loop_pc + 8u, 0x4C820020u); /* bnelr -> inline jump-cache probe to loop_pc */

	const uint32_t saved_rom_base = jit_rom_base, saved_rom_size = jit_rom_size;
	const uint8_t *saved_rom_host = jit_rom_host;
	const uint32_t saved_skip_lo = s_test_skip_poll_lo, saved_skip_hi = s_test_skip_poll_hi;
	ppc_jit_aarch64_flush();
	ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
	s_test_skip_poll_lo = loop_pc;
	s_test_skip_poll_hi = loop_pc + 0x10u;

	ppc_jit_block blk = {};
	const bool compiled = ppc_jit_aarch64_compile(loop_pc, ram, size, &blk) &&
	                      blk.code != NULL && blk.complete;
	if (!compiled) {
		fprintf(stderr, "ACCESS-PC-SELFTEST: FAIL (compile bnelr loop)\n");
		ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
		s_test_skip_poll_lo = saved_skip_lo;
		s_test_skip_poll_hi = saved_skip_hi;
		free(rom);
		return false;
	}

	uint32_t *raw = (uint32_t *)(void *)regs;
	raw[PPCR_GPR(3) / 4] = 1000005u;
	raw[PPCR_LR / 4] = loop_pc;
	raw[PPCR_PC / 4] = loop_pc;
	raw[PPCR_SPCFLAGS / 4] = 0u;
	unsigned dispatches = 0;
	while (raw[PPCR_GPR(3) / 4] != 0u && dispatches < 1000010u) {
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, regs);
		++dispatches;
	}

	ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
	s_test_skip_poll_lo = saved_skip_lo;
	s_test_skip_poll_hi = saved_skip_hi;
	free(rom);

	if (raw[PPCR_GPR(3) / 4] != 0u) {
		fprintf(stderr, "ACCESS-PC-SELFTEST: FAIL (loop did not finish r3=%u)\n",
		        raw[PPCR_GPR(3) / 4]);
		return false;
	}
	fprintf(stderr,
	        "ACCESS-PC-SELFTEST: jit-fastpath settled_mask=0x%016llx dispatches=%u "
	        "probe_hits=%llu probe_miss_mask=%llu PASS\n",
	        (unsigned long long)settled, dispatches,
	        (unsigned long long)jit_fastpath_hits(),
	        (unsigned long long)ppc_jit_aarch64_ilk_miss_mask());
	return true;
}
#endif /* NS_MMIO_BACKPATCH */

/* Skip-poll chaining unit test (NS_TEST_JIT_SKIP_POLL_CYCLE=1), both states of
 * NS_JIT_SKIPPOLL_SELF_CHAIN_REFUSE:
 *  - default (unset, or anything but the literal 1): self, backward and unknown-owner edges into
 *    the skip-poll ranges (DR emulator ROM+0x460000..0x500000, arena [0x68000000, 0x68100000))
 *    chain, the risk accepted in NewSheep#2289;
 *  - armed: exactly those edges are refused (#1952), while forward skip-poll chains and
 *    polled-block loops still chain.
 * Real DR blocks then check compile-time chaining, back-patching, and that range invalidation
 * reverts a live self edge and a live backward edge. It executes no block, so it does NOT
 * establish interrupt latency, and it compiles no arena block (predicate checks only). */
bool ppc_jit_aarch64_test_skip_poll_cycle(uint8_t *ram, size_t size, powerpc_registers *regs)
{ JitCompilerState jit{};
	(void)regs;
	const uint32_t saved_rom_base = jit_rom_base, saved_rom_size = jit_rom_size;
	const uint8_t *saved_rom_host = jit_rom_host;
	const uint64_t saved_emu_base = ns_m18_natmem_emu_base;
	const uint32_t ROMB = 0x50000000u, ROMSZ = 0x00500000u;
	uint8_t *rom = (uint8_t *)calloc(1, ROMSZ);
	if (!rom)
		return false;

	ppc_jit_aarch64_flush();
	ppc_jit_aarch64_set_rom_range(ROMB, ROMSZ, rom);
	ns_m18_natmem_emu_base = 0x100000000ULL;

	const uint32_t dr_a = ROMB + 0x460100u;
	const uint32_t dr_b = ROMB + 0x460200u;
	const uint32_t arena_a = 0x68001000u;
	const uint32_t arena_b = 0x68001200u;
	const uint32_t polled_a = ROMB + 0x100000u;
	const uint32_t dr_self = ROMB + 0x460300u;
	const char *const gate = "NS_JIT_SKIPPOLL_SELF_CHAIN_REFUSE";
	const char *const gate_env = getenv(gate);
	const bool had_gate = gate_env != NULL;
	const std::string saved_gate = had_gate ? gate_env : "";
	const int saved_latch = s_skip_poll_cycle_refuse;
	bool ok = true;

	/* Only the literal 1 arms: re-latch from each environment value. */
	const struct { const char *value; bool armed; } gate_cases[] = {
		{ NULL, false }, { "", false }, { "0", false }, { "true", false }, { "01", false }, { "1", true },
	};
	for (const auto &c : gate_cases) {
		if (c.value) setenv(gate, c.value, 1); else unsetenv(gate);
		s_skip_poll_cycle_refuse = -1;
		if (jit_chain_refuse_skip_poll_cycle(dr_a, dr_a) != c.armed) {
			fprintf(stderr, "SKIP-POLL-CYCLE-TEST: FAIL gate value=%s expected armed=%d\n",
			        c.value ? c.value : "(unset)", (int)c.armed);
			ok = false;
		}
	}
	if (had_gate) setenv(gate, saved_gate.c_str(), 1); else unsetenv(gate);

	/* Predicate checks on both DR and arena skip-poll ranges. */
	if (!jit_pc_skips_entry_poll(dr_a) || !jit_pc_skips_entry_poll(dr_b) ||
	    !jit_pc_skips_entry_poll(arena_a) || !jit_pc_skips_entry_poll(arena_b) ||
	    jit_pc_skips_entry_poll(polled_a)) {
		fprintf(stderr, "SKIP-POLL-CYCLE-TEST: FAIL range predicate\n");
		ok = false;
	}
	const struct { const char *name; uint32_t owner, target; bool refused_when_armed; } edges[] = {
		{ "dr-forward", dr_a, dr_b, false },     { "arena-forward", arena_a, arena_b, false },
		{ "dr-self", dr_a, dr_a, true },         { "arena-self", arena_a, arena_a, true },
		{ "dr-backward", dr_b, dr_a, true },     { "arena-backward", arena_b, arena_a, true },
		{ "dr-unknown-owner", 0u, dr_a, true },  { "arena-unknown-owner", 0u, arena_a, true },
		{ "polled-self", polled_a, polled_a, false },
	};
	for (int armed = 0; armed <= 1; ++armed) {
		s_skip_poll_cycle_refuse = armed;
		for (const auto &e : edges) {
			const bool want = armed && e.refused_when_armed;
			if (jit_chain_refuse_skip_poll_cycle(e.owner, e.target) != want) {
				fprintf(stderr, "SKIP-POLL-CYCLE-TEST: FAIL armed=%d edge=%s expected %s\n",
				        armed, e.name, want ? "refused" : "permitted");
				ok = false;
			}
		}
	}

	/* End-to-end compile + back-patch cycle test in DR skip-poll range:
	 * dr_a: nop; b dr_b  (forward +0x100)
	 * dr_b: nop; b dr_a  (backward -0x100)
	 * dr_self: nop; b dr_self */
	auto put_be32 = [&](uint32_t at, uint32_t w) {
		uint8_t *p = rom + (at - ROMB);
		p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16);
		p[2] = (uint8_t)(w >> 8);  p[3] = (uint8_t)w;
	};
	put_be32(dr_a + 0u, 0x60000000u); /* nop */
	put_be32(dr_a + 4u, 0x480000FCu); /* b dr_a+0x100 == dr_b */
	put_be32(dr_b + 0u, 0x60000000u); /* nop */
	put_be32(dr_b + 4u, 0x4BFFFEFCu); /* b dr_b-0x100 (from dr_b+4) == dr_a */

	put_be32(dr_self + 0u, 0x60000000u); /* nop */
	put_be32(dr_self + 4u, 0x4BFFFFFCu); /* b dr_self */

	ns_m18_natmem_emu_base = saved_emu_base;
	/* Compile the listed blocks in order; the edges that went live and the edges refused in
	 * that step must match. A refusal can be counted at both emission and back-patch, so
	 * only "none" and "at least one" are meaningful for it. */
	auto step = [&](const char *name, int armed, std::initializer_list<uint32_t> pcs,
	                uint64_t want_patched, bool want_refused) {
		const uint64_t patched0 = chain_sites_patched;
		const uint64_t refused0 = chain_skip_poll_cycle_refused;
		for (uint32_t pc : pcs) {
			ppc_jit_block blk = {};
			if (!ppc_jit_aarch64_compile(pc, ram, size, &blk) || !blk.complete) {
				fprintf(stderr, "SKIP-POLL-CYCLE-TEST: FAIL armed=%d %s compile pc=%08x\n",
				        armed, name, pc);
				ok = false;
				return;
			}
		}
		const uint64_t patched = chain_sites_patched - patched0;
		const uint64_t refused = chain_skip_poll_cycle_refused - refused0;
		if (patched != want_patched || (refused != 0) != want_refused) {
			fprintf(stderr, "SKIP-POLL-CYCLE-TEST: FAIL armed=%d %s patched=%llu (want %llu) "
			        "refused=%llu (want %s)\n", armed, name, (unsigned long long)patched,
			        (unsigned long long)want_patched, (unsigned long long)refused,
			        want_refused ? ">=1" : "0");
			ok = false;
		}
	};
	auto invalidate = [&](const char *name, int armed, uint32_t pc, uint32_t want_reverted) {
		ppc_jit_invalidation_effect effect = {};
		ppc_jit_aarch64_invalidate_range_profiled(pc, (uint64_t)pc + 8u, &effect);
		if (effect.blocks_invalidated != 1u || effect.chains_reverted != want_reverted) {
			fprintf(stderr, "SKIP-POLL-CYCLE-TEST: FAIL armed=%d %s invalidated=%u reverted=%u "
			        "(want 1, %u)\n", armed, name, (unsigned)effect.blocks_invalidated,
			        (unsigned)effect.chains_reverted, (unsigned)want_reverted);
			ok = false;
		}
	};
	for (int armed = 0; armed <= 1; ++armed) {
		s_skip_poll_cycle_refuse = armed;
		/* The backward edge dr_b->dr_a is emitted last here (compile-time chain)... */
		ppc_jit_aarch64_flush();
		step("backward-at-compile", armed, { dr_a, dr_b }, armed ? 1u : 2u, armed != 0);
		/* ...and invalidating its target must revert exactly the edges into dr_a. */
		invalidate("backward-revert", armed, dr_a, armed ? 0u : 1u);
		step("backward-relink", armed, { dr_a }, armed ? 1u : 2u, armed != 0);
		/* Here the backward edge is recorded first and back-patched when dr_a appears. */
		ppc_jit_aarch64_flush();
		step("backward-at-backpatch", armed, { dr_b, dr_a }, armed ? 1u : 2u, armed != 0);
		/* A self edge is always back-patched, when its own block is published. Owner and
		 * target die together, so the revert must not depend on a live owner. */
		ppc_jit_aarch64_flush();
		step("self", armed, { dr_self }, armed ? 0u : 1u, armed != 0);
		invalidate("self-revert", armed, dr_self, armed ? 0u : 1u);
		step("self-relink", armed, { dr_self }, armed ? 0u : 1u, armed != 0);
	}
	s_skip_poll_cycle_refuse = saved_latch;

	ppc_jit_aarch64_flush();
	ppc_jit_aarch64_set_rom_range(saved_rom_base, saved_rom_size, saved_rom_host);
	free(rom);
	return ok;
}

#endif /* SHEEPSHAVER && !PPC_JIT_STANDALONE_HARNESS */

#endif /* __aarch64__ */
