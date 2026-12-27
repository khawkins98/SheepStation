#!/usr/bin/env python3
"""Production program producer/applier and execution seams, asset-free controls."""
from pathlib import Path
import argparse
import importlib.util
import os
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[3]
OUTPUT=None


def function(source, signature):
    start=source.index(signature); brace=source.index('{',start);depth=1;end=brace+1
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}');end+=1
    return source[start:end]


class ProgramWitness(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp=tempfile.TemporaryDirectory(prefix='wp4-program-');cls.out=OUTPUT or Path(cls.temp.name)
        cls.out.mkdir(parents=True,exist_ok=True);cls.serial=0
        source=(ROOT/'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text()
        cpu=(ROOT/'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp').read_text()
        cls.driver=function(source,'bool powerpc_cpu::wp4_program_exception(')
        cls.apply=function(source,'void powerpc_cpu::apply_exception_entry(')
        cls.observation_identity=function(source,'Identity observation_identity(')
        cls.cached=function(cpu,'for (int k = 0; k < block_size; ++k, ipc += 4)')
        token='const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),jit_block_start_pc,0,true);'
        post='wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),true);'
        fn='ppc_jit_invoke(fn, (void*)regs_ptr());'
        for section in cpu.split(token)[1:]:
            end=section.index(post)
            assert fn in section[:end] and section.index(fn)<end
        section=cpu[cpu.index(token):];section=section[:section.index(post)+len(post)]
        # The ordinary fn arm of the real cold seam, in SOURCE order. Profiler
        # alternatives are excluded; moving post before fn must turn this red.
        positions=[(section.index(token),token),(section.rindex(fn),fn),(section.index(post),post)]
        cls.native='\n'.join(text for _,text in sorted(positions))

        assert cls.driver.index('core().begin(')<cls.driver.index('ns_nk_republish_ecb_live(')
        assert cls.driver.index('committed_entry(')>cls.driver.index('apply_exception_entry(plan,')
        kernel = cls.driver.index('ns_nk_republish_ecb_live(')
        assert cls.driver.index('guest_vector_enter(') < kernel
        assert kernel < cls.driver.index('committed_entry(')<cls.driver.index('s.delivered[cause]++', kernel)
        assert cls.apply.index('core().applying(')<cls.apply.index('srr0_reg() =')
        # Pin the real selected loops, not a fabricated pre-only dispatcher.
        assert cpu.count('const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),jit_block_start_pc,0,true);')==2
        assert cpu.count('wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),true);')==2
        assert (cpu.count('bi->di[k].execute(this, bi->di[k].opcode);\n                        wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),false);')
                + cpu.count('block_di[k].execute(this, block_di[k].opcode);\n                        wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),false);')) == 3
        assert 'ns_wp4_program_after(program_token,regs_ptr(),false);' in cpu.split('ii->execute(this, opcode);')[-1]
        for frag in (cpu.split('bi->di[k].execute(this, bi->di[k].opcode);')[1:]
                     + cpu.split('block_di[k].execute(this, block_di[k].opcode);')[1:]):
            assert 'pc() != ipc + 4' in frag[:3000]
        assert 'core().stop("execution-scope-change")' in function(cpu,'static void guest_data_mmu_advance_scope_serial(')
        cls.template=r'''
#define SHEEPSHAVER 1
// NS_EXC_RING is observation-only and default off; the extracted applier and DEC
// slices name its hooks, which compile to nothing here (as in the wp3-stage3 fixture).
#define NS_EXC_RING_APPLY(regs, plan, kind, site) do { } while (0)
#define NS_EXC_RING_HINT(v) do { } while (0)
#define NS_EXC_RING_DIRECT(regs, plan, vec, site) do { } while (0)
#include "wp4_program_witness.h"
#include "wp4_dec_frame.h"
#include "ns_wp4_program_exc.h"
#include <cassert>
#include <cstdlib>
#include <string>
extern "C" void ns_dispatch_observe_arm(uint64_t bit){assert(bit==NS_DOBS_WP4_PROGRAM && wp4_program_witness::active.load());}
using uint32=uint32_t;
struct powerpc_registers { uint32 pc=0x400c,msr=0xf072,srr0=0x77,srr1=0x88,sdr1=0x10000,sprg[4]={},gpr[32]={},lr=0x1234; };
namespace wp4_program_witness { std::atomic<bool> active{false};std::atomic<bool> enabled{true};
static Core recorder;Core &core(){return recorder;}
static Identity ctx;
Identity identity(const powerpc_registers *r){auto i=ctx;if(i.registers!=uintptr_t(r))return {};return i;}
uint64_t before_active(const powerpc_registers *r,uint32 pc,uint32 op,bool native){return core().before(capture(*r),observation_identity(r),pc,op,native);}
void after_active(uint64_t token,const powerpc_registers *r,bool native){core().after(token,capture(*r),observation_identity(r),native);}
static std::string recorded;static bool broken_output=false;
static bool sink(void *,const char *p,size_t n){if(broken_output)return false;recorded.append(p,n);return true;}
}
// Real inactive DEC Core dependency from the common applier/cached boundary.
// Active cross-observer custody is exercised with production TLS in DEC fixture.
namespace wp4_dec_frame {
std::atomic<bool> active{false},enabled{false},pending_boundary{false};
Core &core(){static Core c;return c;}
Identity identity(const powerpc_registers *r){auto i=wp4_program_witness::ctx;return {i.owner,uintptr_t(r),i.scope,i.depth};}
void boundary_active(const powerpc_registers *r,uint32_t pc){core().boundary(pc,identity(r));}
}
static uint32 ns_m18_vm_shadow_active_flag=0;static bool scope=true,resolved=true;
static bool NkSupervisorEnabled(){return true;}
static bool TrampolineLoaderRomIdentityBound(){return scope;}
static bool TrampolineLoaderActiveRomIsExactV0228(){return scope;}
static uint32 ns_nk_live_kdp_base(uint32){return 0x10000;}
template<class... A> void ns_nk_republish_ecb_live(A...){}
template<class... A> void ns_m18_heavy_resume_redirect(A...){}
template<class... A> void ns_diag_seed_dispatch_live(A...){}
template<class... A> void ns_m18_paged_read_dump(A...){}
template<class... A> void ns_m18_systask_shim(A...){}
template<class... A> void SheepExcProgramShim(A...){}
template<class... A> void ns_wp3_apply_count(A...){}
template<class... A> static bool ns_wp3_srr_write_before(A...){return false;}
template<class... A> static void ns_wp3_srr_write_after(A...){}
extern "C" ExcTransition SheepExcProgramVectorNk(uint32 pc,uint32 msr,uint32){return {pc,msr&EXC_SRR1_KEEP_MASK,msr&~EXC_MSR_CLEAR_MASK,resolved?0x5000u:EXC_PC_UNRESOLVED};}
namespace wp4_ext_trial {bool active=false,context_open=false;template<class...A>void context_exception(A...){} }
// This fixture measures the kernel witness. The guest vector lane
// exercises the separate physical stub and cannot supply kernel evidence.
// GCC can retain the foreign branch at -O0 even with a constexpr false
// predicate. Supply its link dependency and fail if this fixture takes it.
ExcTransition ExcEnter(uint32_t,uint32_t,ExcClass,const ExcEntryTable *){std::abort();}
namespace ns_guest_vec {constexpr uint32 kProgram=0x700;}
class powerpc_cpu;
struct Decoded {void (*execute)(powerpc_cpu *,uint32);uint32 opcode;};
struct Block {using decode_info = Decoded; uint32 pc;int size;Decoded *di;};
static bool ns_copy_call_observer_on=false,ns_loader_read_on=false;
static bool ns_test_vector_restart_observer_active(){return false;}
static bool ns_icount_armed(){return false;}
static const int NS_VIRT_TICK_LANE_CACHED=1;
template<class... A> void ns_test_vector_restart_observe(A...){}
template<class... A> void ns_copy_call_observe(A...){}
template<class... A> void ns_loader_read_instruction(A...){}
template<class... A> void ns_icount_add(A...){}
class powerpc_cpu {
public:powerpc_registers r;
struct { uintptr_t start = 0, end = 0; } cache_range;
void execute_invalidate_cache_range(uint32, uint32) {}
static constexpr bool guest_vector_foreign(){return false;}
void guest_vector_enter(uint32,const ExcTransition &,const char *){std::abort();}
powerpc_registers &regs(){return r;}powerpc_registers *regs_ptr(){return &r;}
uint32 &pc(){return r.pc;}uint32 &lr(){return r.lr;}uint32 &gpr(unsigned n){return r.gpr[n];}
uint32 &sprg_reg(unsigned n){return r.sprg[n];}uint32 &srr0_reg(){return r.srr0;}uint32 &srr1_reg(){return r.srr1;}
uint32 dummy=0;uint32 &dar_reg(){return dummy;}uint32 &dsisr_reg(){return dummy;}
unsigned current_execute_depth(){return 1;}void set_msr_architectural(uint32 msr){r.msr=msr;}
void run_native();void run_cached(Block *bi);
bool wp4_program_exception(uint32,int);void apply_exception_entry(const ExcEntryPlan &,const char * =nullptr,const char * =nullptr);
};
namespace wp4_program_witness { /* OBSERVATION_IDENTITY */ }
 void powerpc_cpu::run_native() {
 uint32 jit_block_start_pc=pc();
 auto fn=[](void *p){static_cast<powerpc_registers *>(p)->pc+=4;};
 auto ppc_jit_invoke=[](auto f,void *p){f(p);};
 /* NATIVE */
}
void powerpc_cpu::run_cached(Block *bi) {
 bool wp3_msr_block=false,wp3_exact_msr_poll_pending=false;
 uint32 ipc=bi->pc;
 const int block_size=bi->size;
 Block::decode_info *const block_di=bi->di;
 /* CACHED */
}
/* APPLY */
/* DRIVER */
int main(int argc,char **argv){
 using namespace wp4_program_witness;
 const std::string mode=argc>1?argv[1]:"native";const bool priv=argc>2 && !strcmp(argv[2],"privileged");
 powerpc_cpu cpu;ctx={uintptr_t(&cpu),uintptr_t(&cpu.r),11,1};
 cpu.r.gpr[1]=0x2000;cpu.r.gpr[5]=0x01234567;cpu.r.gpr[6]=0x89abcdef;cpu.r.gpr[7]=0x6a17;
 if(mode=="wrong-nonce")cpu.r.gpr[6]^=1;
 if(mode=="wrong-pr")cpu.r.msr&=~0x4000u;
 if(mode=="scope")scope=false;
 if(mode=="unresolved")resolved=false;
 if(mode=="depth")ctx.depth=2;
 auto &state=ns_wp4_program_exc_state();state.illegal=!priv;state.privileged=priv;
 core().configure("0123456789abcdef",!priv,priv,mode!="wp3",sink,nullptr);core().scope_supported=true;
 if(mode=="output")broken_output=true;
 if(mode=="cached-break") {
  Decoded instructions[]={{[](powerpc_cpu *p,uint32 op){p->wp4_program_exception(op,0);},0},
    {[](powerpc_cpu *p,uint32){++p->r.gpr[9];p->r.pc+=4;},0x60000000}};
  Block block={cpu.r.pc,2,instructions};cpu.run_cached(&block);
  assert(cpu.r.gpr[9]==0 && cpu.r.pc==0x5000);
 } else
 cpu.wp4_program_exception(mode=="wrong-opcode"?4u:(priv?0x7ce000a6u:0u),mode=="wrong-cause"?!priv:priv);
 if(mode=="competing")cpu.apply_exception_entry(ExcEntryPlan(ExcTransition{0,0,0,0x6000}));
 if(mode=="nested")core().stop("execution-scope-change");
 if(mode=="scope-after")scope=false;
 if(mode=="serial")++ctx.scope;
 if(mode=="owner")++ctx.owner;
 if(mode=="duplicate")core().committed_entry(capture(cpu.r),ctx);
 const bool native=mode!="interpreter";
 const uint32 before_pc=mode=="stale-tail"?0x4010:cpu.r.pc;
 if(mode=="unexpected-first")cpu.r.pc+=4;
 const uint64_t token=(mode=="native" || mode=="cached-break" || mode=="no-pre")?0:ns_wp4_program_before(&cpu.r,mode=="unexpected-first"?cpu.r.pc:before_pc,native?0:0x60000000,native);
 // Actual call between production hook adapters. Removing post must leave the
 // evidence pre-only, even though this fixture's handler function did return.
 auto fn=[&](powerpc_registers *r){if(mode!="cap")r->pc+=4;};
 if(mode=="native" || mode=="cached-break")cpu.run_native();else fn(&cpu.r);
 if(mode!="pre-only")ns_wp4_program_after(token,&cpu.r,native);
 if(mode=="stale-token")core().after(token+1,capture(cpu.r),ctx,native);
 if(mode=="cap")for(int i=0;i<10;++i)ns_wp4_program_before(&cpu.r,0x5000,0,native);
 else ns_wp4_program_before(&cpu.r,cpu.r.pc,0,native);
 core().stop("fixture-end");
 if(mode=="reconfigure")assert(!core().configure("0123456789abcdef",true,false,true,sink,nullptr));
 fwrite(recorded.data(),1,recorded.size(),stdout);fprintf(stdout,"STATUS %s\n",core().status);
}
'''
        cls.binary=cls.compile(cls.template.replace('/* NATIVE */',cls.native).replace('/* CACHED */',cls.cached).replace('/* OBSERVATION_IDENTITY */',cls.observation_identity).replace('/* APPLY */',cls.apply).replace('/* DRIVER */',cls.driver),'producer')
        spec=importlib.util.spec_from_file_location('app_receipt',ROOT/'tools/experimental/wp4-program-stimulus/receipt.py')
        cls.receipt=importlib.util.module_from_spec(spec);spec.loader.exec_module(cls.receipt)

    @classmethod
    def tearDownClass(cls):cls.temp.cleanup()
    @classmethod
    def compile(cls,text,name):
        p=cls.out/(name+'.cpp');p.write_text(text);b=cls.out/name
        r=subprocess.run(['c++','-std=c++17','-I'+str(ROOT/'SheepShaver/src/include'),str(p),'-o',str(b)],capture_output=True,text=True, timeout=120)
        (cls.out/(name+'-build.log')).write_text(r.stdout+r.stderr);assert r.returncode==0,r.stderr
        return b
    def run_case(self,mode='native',cause='illegal',binary=None,expected_failure=False):
        r=subprocess.run([str(binary or self.binary),mode,cause],capture_output=True,text=True, timeout=30)
        type(self).serial+=1;(self.out/f'case-{self.serial:03}.log').write_text(f'{mode} {cause}\n'+r.stdout+r.stderr)
        if expected_failure:self.assertNotEqual(r.returncode,0,r.stderr)
        else:self.assertEqual(r.returncode,0,r.stderr)
        return r.stdout
    def test_actual_producer_and_applier(self):
        for mode in ['native','interpreter','reconfigure']:
            for cause in ['illegal','privileged']:
                log=self.run_case(mode,cause)
                self.assertIn('event=cause',log);self.assertIn('event=entry',log)
                self.assertIn('event=handler-executed',log);self.assertIn('STATUS interval-observed',log)
                self.assertIn('returned_pc=00005004',log)
                self.assertIn('kind='+('native-C-interval-returned' if mode!='interpreter' else 'interpreter-instruction-completed'),log)
    def test_refusals_preserve_partial_events(self):
        for mode in ['wrong-nonce','wrong-opcode','wrong-cause','scope','depth','wp3','competing','nested','serial','owner','duplicate','stale-tail','stale-token','cap','output','pre-only','no-pre','unexpected-first','scope-after','unresolved']:
            log=self.run_case(mode,'privileged' if mode=='wrong-pr' else 'illegal')
            self.assertNotIn('STATUS interval-observed',log,mode)
            if mode=='pre-only':self.assertNotIn('event=handler-executed',log)
            if mode=='cap':self.assertIn('boundary-cap',log)
            if mode=='unresolved':self.assertIn('unresolved-target',log);self.assertNotIn('event=entry ',log)
            if mode=='output':self.assertIn('STATUS output-failed',log)
            if mode in ['competing','nested','serial','owner','duplicate','stale-tail']:
                self.assertIn('event=entry',log)
        self.assertNotIn('STATUS interval-observed',self.run_case('wrong-pr','privileged'))
    def test_omitted_real_entry_write_is_caught(self):
        for register,needle in [('pc','pc() = plan.entry.pc;'),('srr0','srr0_reg() = plan.entry.srr0;'),('srr1','srr1_reg() = plan.entry.srr1;')]:
            self.assertEqual(self.apply.count(needle),1)
            bad=self.template.replace('/* NATIVE */',self.native).replace('/* CACHED */',self.cached).replace('/* OBSERVATION_IDENTITY */',self.observation_identity).replace('/* APPLY */',self.apply.replace(needle,'/* omitted real entry write */')).replace('/* DRIVER */',self.driver)
            binary=self.compile(bad,'omit-real-'+register+'-write');log=self.run_case(binary=binary)
            self.assertIn('entry-readback',log);self.assertNotIn('event=entry ',log);self.assertNotIn('STATUS interval-observed',log)
    def test_actual_cached_tail_break_and_mutant(self):
        self.assertIn('STATUS interval-observed',self.run_case('cached-break'))
        needle='if ((wp3_msr_block && (wp3_exact_msr_poll_pending || (regs().msr & 1u))) || pc() != ipc + 4)'
        self.assertIn(needle,self.cached)
        mutated=self.cached.replace(needle,'if (false)')
        bad=self.template.replace('/* NATIVE */',self.native).replace('/* CACHED */',mutated).replace('/* OBSERVATION_IDENTITY */',self.observation_identity).replace('/* APPLY */',self.apply).replace('/* DRIVER */',self.driver)
        binary=self.compile(bad,'omit-cached-tail-break')
        self.run_case('cached-break',binary=binary,expected_failure=True)
    def test_omitted_actual_native_post_hook_is_caught(self):
        post='wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),true);'
        bad=self.template.replace('/* NATIVE */',self.native.replace(post,'/* omitted actual native post hook */')).replace('/* CACHED */',self.cached).replace('/* OBSERVATION_IDENTITY */',self.observation_identity).replace('/* APPLY */',self.apply).replace('/* DRIVER */',self.driver)
        binary=self.compile(bad,'omit-native-post');log=self.run_case(binary=binary)
        self.assertNotIn('event=handler-executed',log);self.assertNotIn('STATUS interval-observed',log)
    def test_external_before_join(self):
        log=self.run_case();line=next(x for x in log.splitlines() if 'event=cause ' in x)
        record=dict(x.split('=',1) for x in line.split()[1:])
        nonce='0123456789abcdef';build='1122334455667788'
        def before(entry=0x4000):
            return (f'WP4BEFOREv1 nonce={nonce} mode=illegal build={build} descriptor=00003000 toc=00008000 entry={entry:08x} pc={entry+12:08x} word=00000000 hi=01234567 lo=89abcdef words=7c651b78,7c862378,38e06a17,00000000,7ce33b78,4e800020\r').encode()
        self.receipt.match_ss_cause(before(),nonce,'illegal',build,record)
        for data,n,m,b in [(before(0x6000),nonce,'illegal',build),(before(),nonce,'illegal','8877665544332211')]:
            with self.assertRaises(ValueError):self.receipt.match_ss_cause(data,n,m,b,record)
        for key in ['nonce','pc','opcode','r5','r6','r7','validated','actual_cause','event']:
            changed=dict(record);changed[key]='0' if key=='validated' else '1'
            with self.assertRaises(ValueError):self.receipt.match_ss_cause(before(),nonce,'illegal',build,changed)

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--output',type=Path);args,remaining=p.parse_known_args();OUTPUT=args.output
    unittest.main(argv=[__file__,*remaining])
