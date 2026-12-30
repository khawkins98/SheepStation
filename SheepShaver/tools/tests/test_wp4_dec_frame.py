#!/usr/bin/env python3
"""Actual DEC producer/applier, TLS and BOTH RFI commit fragments; no guest."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[3]
OUTPUT=None

def function(text,signature):
    start=text.index(signature);a=text.index('{',start);depth=1;b=a+1
    while depth:
        depth+=(text[b]=='{')-(text[b]=='}');b+=1
    return text[start:b]

class DecFrame(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp=tempfile.TemporaryDirectory(prefix='dec-frame-');cls.out=OUTPUT or Path(cls.tmp.name);cls.out.mkdir(parents=True,exist_ok=True)
        main=(ROOT/'SheepShaver/src/Unix/main_unix.cpp').read_text()
        assert main.index('wp4_dec_frame::init();')<main.index('ns_run_opcode_test();')
        execute=(ROOT/'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text()
        cpu=(ROOT/'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp').read_text()
        glue=(ROOT/'SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp').read_text()
        scope=cpu[cpu.index('struct GuestDataMmuCpuExecutionTls {'):cpu.index('} // anonymous namespace',cpu.index('struct GuestDataMmuCpuExecutionTls {'))]
        identity=function(cpu,'Identity identity(const powerpc_registers *r)')
        apply=function(execute,'void powerpc_cpu::apply_exception_entry(')
        start=glue.index('const ExcEntryPlan dec_plan =')
        delivery=glue[start:glue.index('\n\texc_stat_delivered_dec++;',start)]
        start=glue.index('const uint32 dec_vec_base = sprg_reg(3);')
        resolution=glue[start:glue.index('\n\t\tif (live_dec == 0)',start)]
        begin=next(x.strip() for x in glue.splitlines() if 'wp4_dec_frame::begin(static_cast<' in x)
        assert glue.index(begin)<glue.index('const uint32 dec_vec_base = sprg_reg(3);')
        assert apply.index('core().applying_entry(')<apply.index('srr0_reg() =')
        rfi=function(execute,'void powerpc_cpu::execute_rfi(')
        fast=rfi[rfi.index('uint32 next_pc, next_msr;'):rfi.index('rfi_latch.fast_hits++;')]
        slow=rfi[rfi.index('const uint64_t dec_token =',rfi.index('ns_nk_copy_access::on_rfi')):rfi.index('if (__builtin_expect(wp4_ext_trial::active',rfi.index('ns_nk_copy_access::on_rfi'))]
        math='ExcRfi(rfi_srr0, rfi_srr1, old_msr, &new_pc, &new_msr);'
        assert math in rfi
        predicate=rfi[rfi.index('ns_wp3_rfi_latch_fast_eligible('):rfi.index('true)) {')]
        assert 'wp4_dec_frame' not in predicate # observation must not force slow RFI
        assert fast.index('rfi_after_active')<len(fast) and slow.index('rfi_after_active')<len(slow)
        assert 'cpu->apply_exception_entry(' in function(cpu,'static void guest_isi_apply_plan(')
        assert 'apply_exception_entry(dsi_exception_entry_plan(plan)' in execute
        # #2210: the research vector guard (and its v02.27 admission) was retired.
        assert 'ns_m18_vector_unavailable_guard' not in cpu
        program_identity=function(cpu[cpu.index('namespace wp4_program_witness {'):],'Identity identity(')
        program_observation_identity=function(execute,'Identity observation_identity(')
        cls.parts=dict(PROGRAM_IDENTITY=program_identity,PROGRAM_OBSERVATION_IDENTITY=program_observation_identity,SCOPE=scope,IDENTITY=identity,APPLY=apply,DELIVERY=delivery,RESOLUTION=resolution,BEGIN=begin,FAST=fast,SLOW=math+'\n'+slow)
        cls.template=r'''
#define SHEEPSHAVER 1
// NS_EXC_RING is observation-only and default off; the extracted applier and DEC
// slices name its hooks, which compile to nothing here (as in the wp3-stage3 fixture).
#define NS_EXC_RING_APPLY(regs, plan, kind, site) do { } while (0)
#define NS_EXC_RING_HINT(v) do { } while (0)
#define NS_EXC_RING_DIRECT(regs, plan, vec, site) do { } while (0)
#include "wp4_dec_frame.h"
#include "wp4_program_witness.h"
#include "ns_architecture.h"
#include "ns_guest_vm.h"
#include "ns_wp3_rfi_latch.h"
#include "exc_inject.h"
#include <cassert>
#include <cstdlib>
#include <string>
#include <map>
#include <memory>
using uint32=uint32_t;
struct Flag {uint32 v=0;uint32 get()const{return v;}void set(uint32 x){v=x;}};
struct powerpc_registers {uint32 pc=0x6806c4f4,msr=0xf032,srr0=0,srr1=0,sdr1=0x10000,sprg[4]={0x10000,0,0,0x20000},gpr[32]={},lr=0x1234,ctr=0x55;Flag cr,xer;};
static bool support=true,readable=true;static unsigned reads=0;static uint32 selected=0x5000;
static uint32 RAMBase=0,RAMSize=0x40000,ns_xlate_requested=1,ns_xlate_armed=1,ns_m18_vm_shadow_active_flag=0;
static uintptr_t VMBaseDiff=0;
// #3451: the published guest VM policy the scope guard reads; 0 = hybrid (VM off), the arm this
// fixture has always modelled. main_unix.cpp owns the real definition.
extern "C" volatile int ns_guest_vm_published=0;extern "C" char ns_guest_vm_published_source[96]={};
static std::map<uint32,uint32> memory={{0xfff8,0x11000},{0xffec,0x12000},{0x11088,0x12000},{0x20024,0x5000}};
static const char *PrefsFindString(const char *){return "coherent";}
static bool NkSupervisorEnabled(){return support;}
static bool TrampolineLoaderRomIdentityBound(){return support;}
static bool TrampolineLoaderActiveRomIsExactV0228(){return support;}
static uint32 ns_nk_live_kdp_base(uint32 sdr){return sdr;}
static uint32 vm_wrap_address(uint32 a){return a;}
static bool vm_is_mmio(uint32){return false;}
static bool ns_host_span_readable(uintptr_t,size_t){return readable;}
static uint32 vm_phys_read_memory_4(uint32 a){++reads;return memory[a];}
static bool ns_nk_phys_read32(uint32 a,uint32 *out,void *){if((a&3u)||a<RAMBase||a-RAMBase>RAMSize-4u||vm_is_mmio(a)||vm_is_mmio(a+3u)||!ns_host_span_readable(VMBaseDiff+vm_wrap_address(a),4))return false;*out=vm_phys_read_memory_4(a);return true;}
static uint32 nk_kdp_read32(uint32 a,void *){++reads;return memory[a];}

static void pml_live_notify_msr(uint32){}
static void ns_wp3_apply_count(bool,bool,bool){}
template<class...T>static bool ns_wp3_srr_write_before(T...){return false;}
template<class...T>static void ns_wp3_srr_write_after(T...){}
namespace wp4_ext_trial {bool active=false,context_open=false;template<class...T>void context_exception(T...){} }
class powerpc_cpu {
public:powerpc_registers r;unsigned depth=1;bool published=true;
struct { uintptr_t start = 0, end = 0; } cache_range;
void execute_invalidate_cache_range(uint32, uint32) {}
void *regs_for_jit(){return &r;}powerpc_registers &regs(){return r;}powerpc_registers *regs_ptr(){return &r;}
uint32 &pc(){return r.pc;}uint32 &lr(){return r.lr;}uint32 &gpr(unsigned i){return r.gpr[i];}
uint32 &sprg_reg(unsigned i){return r.sprg[i];}uint32 &srr0_reg(){return r.srr0;}uint32 &srr1_reg(){return r.srr1;}
uint32 dummy=0;uint32 &dar_reg(){return dummy;}uint32 &dsisr_reg(){return dummy;}
unsigned current_execute_depth(){return depth;}void set_msr_architectural(uint32 v){r.msr=v;}
void apply_exception_entry(const ExcEntryPlan &,const char * =nullptr,const char * =nullptr);
bool deliver();void rfi(bool);
};
// Keep the real program Core in the extracted common TLS/applier contract.
namespace wp4_program_witness {
std::atomic<bool> active{false},enabled{false};
Core &core(){static Core c;return c;}
}
/* SCOPE */
namespace wp4_program_witness {
/* PROGRAM_IDENTITY */
/* PROGRAM_OBSERVATION_IDENTITY */
}

namespace wp4_dec_frame { /* IDENTITY */ }
extern "C" void ns_dispatch_observe_arm(uint64_t bit){assert((bit==NS_DOBS_WP4_DEC_FRAME && wp4_dec_frame::pending_boundary.load()) || (bit==NS_DOBS_WP4_PROGRAM && wp4_program_witness::active.load()));}
#include "ppc-wp4-dec-frame.inc"
/* APPLY */
bool powerpc_cpu::deliver(){
 const uint32 restart_pc=pc();
 /* BEGIN */
 /* RESOLUTION */
 if(!live_dec)return false;
 ExcEntryTable table{};table.interrupt_entry=live_dec;
 ExcTransition t=ExcEnter(restart_pc,r.msr,EXC_DECREMENTER,&table);
 const bool dec_published=published;
 /* DELIVERY */
 return true;
}
static unsigned le_edges;
static void ppc_le_edge_note(uint32 before,uint32 after,const char *,uint32){
 assert(((before^after)&1u)!=0); ++le_edges;
}
void powerpc_cpu::rfi(bool fast){
 const uint32 opcode=0x4c000064,cur_pc=pc(),rfi_srr0=r.srr0,rfi_srr1=r.srr1,old_msr=r.msr;
 auto &rfi_latch=ns_wp3_rfi_latch_state();rfi_latch.notify_pml_msr=false;
 if(fast){/* FAST */}else{uint32 new_pc,new_msr;/* SLOW */}
}
int main(int argc,char **argv){
 using namespace wp4_dec_frame;std::string mode=argc>1?argv[1]:"fast";
 setenv("NS_WP4_DEC_FRAME","0123456789abcdef",1);unsetenv("NS_WP3");unsetenv("NS_EXC_ENTRY");
 if(mode=="off")unsetenv("NS_WP4_DEC_FRAME");
 if(mode=="invalid")setenv("NS_WP4_DEC_FRAME","1",1);
 if(mode=="legacy")setenv("NS_WP3","line",1);
 if(mode=="output"){core().configure("0123456789abcdef",true,[](void *,const char *,size_t){return false;},nullptr);assert(!enabled.load() && !active.load());return 0;}
 init();powerpc_cpu cpu;cpu.r.gpr[1]=0x3000;cpu.r.cr.set(0xa5a5);cpu.r.xer.set(0x100);
 GuestDataMmuCpuExecutionScope scope(&cpu,&cpu.r);
 if(mode=="depth")cpu.depth=2;
 if(mode=="scope")support=false;
 if(mode=="unreadable")readable=false;
 if(mode=="unresolved")memory[0x20024]=0;
 if(mode=="alternate-target")memory[0x20024]=0x7000;
 if(mode=="unpublished")cpu.published=false;
 // A matching active CB at return cannot repair an inconsistent entry
 // TCB+88 association. These are synthetic fixture inputs, not a live DEC.
 if(mode.find("entry-cb-mismatch")==0 || mode.find("persistent-cb-mismatch")==0)memory[0x11088]=0x14000;
 if(mode=="program-competing" || mode=="program-scope"){
  cpu.r.gpr[5]=0x01234567;cpu.r.gpr[6]=0x89abcdef;cpu.r.gpr[7]=0x6a17;
  auto &program=wp4_program_witness::core();program.configure("0123456789abcdef",true,false,true,
   [](void *,const char *p,size_t n){return fwrite(p,1,n,stderr)==n;},nullptr);program.scope_supported=true;
  program.begin(wp4_program_witness::capture(cpu.r),wp4_program_witness::identity(&cpu.r),0,0,true);
  assert(wp4_program_witness::active.load());
  if(mode=="program-scope"){
   {GuestDataMmuCpuExecutionScope nested(&cpu,&cpu.r);}
   assert(!wp4_program_witness::active.load());assert(!strcmp(program.status,"unmeasured"));
  }
 }
 bool delivered=cpu.deliver();
 if(mode.find("entry-cb-mismatch")==0)memory[0x11088]=0x12000;
 if(mode=="program-competing")assert(!wp4_program_witness::active.load() && !strcmp(wp4_program_witness::core().status,"refused"));
 if(mode=="off" || mode=="invalid" || mode=="legacy")assert(reads==1); // existing resolver only
 if(mode=="unresolved"){assert(!delivered);assert(!active.load());return 0;}
 if(mode=="competing" || mode=="identical"){
  auto plan=ExcEntryPlan::with_sprg_save(ExcTransition{cpu.r.srr0,cpu.r.srr1,cpu.r.msr,cpu.r.pc},cpu.r.sprg[1],cpu.r.sprg[2]);
  cpu.apply_exception_entry(plan); // same numerical entry still consumes no fresh permit
 }
 if(mode=="serial"){GuestDataMmuCpuExecutionScope nested(&cpu,&cpu.r);}
 powerpc_cpu other;std::unique_ptr<GuestDataMmuCpuExecutionScope> foreign;
 if(mode=="wrong-owner")foreign.reset(new GuestDataMmuCpuExecutionScope(&other,&cpu.r));
 if(mode=="wrong-registers")foreign.reset(new GuestDataMmuCpuExecutionScope(&cpu,&other.r));
 if(mode=="wrong-depth")cpu.depth=2;
 if(mode=="wrong-boundary")cpu.r.pc+=4;
 if(mode!="no-boundary")ns_wp4_dec_boundary(&cpu.r,cpu.r.pc);
 if(mode=="changed"){memory[0xfff8]=0x13000;memory[0x13088]=0x12000;} // equal CB bytes, different active TCB
 if(mode.find("return-cb-mismatch")==0)memory[0x11088]=0x14000; // active CB unchanged, TCB+88 disagrees
 if(mode=="sink-cap"){core().stop("fixture-boundary");cpu.r.pc=0x6806c4f4;cpu.r.msr=0xf032;core().begin(capture(cpu.r),{0x10000,0x11000,0x12000,0x12000,true},identity(&cpu.r),true);for(unsigned n=0;n<2000;++n)core().resolved(cpu.r.sprg[3],selected);assert(!enabled.load() && !active.load());return 0;}
 if(mode=="unreadable-after")readable=false;
 if(mode=="raw-diff" || mode=="raw-diff-slow"){
  // Distinct synthetic changes expose swapped fields and a dropped upper GPR
  // bank. Change SRR1, the input to RFI, so the real commit supplies the MSR.
  cpu.r.gpr[0]=1;cpu.r.gpr[7]=2;cpu.r.gpr[16]=3;cpu.r.gpr[31]=4;
  cpu.r.lr^=0x10000000;cpu.r.ctr^=0x02000000;
  cpu.r.cr.set(0xffffffff);cpu.r.xer.set(0x76543210);cpu.r.srr1^=0x2000;
 }
 cpu.r.pc=0x6000;
 if(mode=="no-rfi"){core().stop("fixture-no-rfi");return 0;}
 if(mode=="caps"){
  for(unsigned n=1;n<104;++n){core().stop("quota-control");cpu.r.pc=wp4_arena_poll::sites[n/8];cpu.r.msr=0xf032;cpu.deliver();}
  core().stop("quota-control");for(auto pc:wp4_arena_poll::sites)assert(!core().wants(pc));
  return 0;
 }
 if(mode=="wrong-return")cpu.r.srr0+=4;
 cpu.rfi(mode!="slow" && mode.find("-slow")==std::string::npos);core().stop("fixture-end");
 if(mode=="off"){
  // A fast RFI bypasses the setter. Count both changes and exclude a steady LE return.
  assert(le_edges==0);cpu.r.srr1|=1u;cpu.rfi(true);assert(le_edges==1);
  cpu.rfi(true);assert(le_edges==1);
  cpu.r.srr1&=~1u;cpu.rfi(true);assert(le_edges==2);
 }
}
'''
        cls.source_paths=['SheepShaver/src/Unix/main_unix.cpp','SheepShaver/src/include/wp4_dec_frame.h','SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-wp4-dec-frame.inc','SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp','SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp','SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp','SheepShaver/src/machine/exc_core.cpp','SheepShaver/src/machine/exc_inject.cpp','SheepShaver/tools/tests/test_wp4_dec_frame.py']
        cls.source_before={p:hashlib.sha256((ROOT/p).read_bytes()).hexdigest() for p in cls.source_paths}
        cls.good=cls.compile(cls.render(),'producer')

    @classmethod
    def tearDownClass(cls):
        after={p:hashlib.sha256((ROOT/p).read_bytes()).hexdigest() for p in cls.source_paths}
        assert after==cls.source_before,'source changed during production extraction controls'
        receipt={'source_sha256':after,'compiled_sha256':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in cls.out.iterdir() if p.is_file() and p.suffix==''},'scope':'asset-free actual producer/applier/TLS and fast/slow RFI fragments, not a Mac OS or full dispatcher acceptance result'}
        (cls.out/'source-and-binary-receipt.json').write_text(json.dumps(receipt,indent=2)+'\n')
    @classmethod
    def render(cls,**replacements):
        s=cls.template
        for key,value in dict(cls.parts,**replacements).items():s=s.replace('/* '+key+' */',value)
        return s
    @classmethod
    def compile(cls,text,name):
        source=cls.out/(name+'.cpp');source.write_text(text);binary=cls.out/name
        cmd=['c++','-std=c++17','-I'+str(ROOT/'SheepShaver/src/include'),'-I'+str(ROOT/'SheepShaver/src/kpx_cpu/src/cpu/ppc'),str(source),str(ROOT/'SheepShaver/src/machine/exc_core.cpp'),str(ROOT/'SheepShaver/src/machine/exc_inject.cpp'),'-o',str(binary)]
        r=subprocess.run(cmd,capture_output=True,text=True, timeout=120);(cls.out/(name+'.compile.log')).write_text(r.stdout+r.stderr)
        if r.returncode:raise RuntimeError(r.stderr)
        return binary
    def run_case(self,mode,binary=None):
        r=subprocess.run([str(binary or self.good),mode],capture_output=True,text=True,env={k:v for k,v in os.environ.items() if not k.startswith('NS_')}, timeout=30)
        (self.out/((binary or self.good).name+'-'+mode+'.log')).write_text(r.stdout+r.stderr)
        self.assertEqual(r.returncode,0,r.stderr);return r.stderr
    def test_both_actual_commits_and_raw_policy(self):
        for mode in ['fast','slow','alternate-target']:
            text=self.run_case(mode);self.assertIn('status=same-context-immediate-commit-observed',text);self.assertIn('register_policy=unmeasured',text)
    def test_raw_register_differences_at_both_commits(self):
        expected = {
            'gpr_mask': '80010081', 'lr_xor': '10000000', 'ctr_xor': '02000000',
            'cr_xor': 'ffff5a5a', 'xer_xor': '76543310', 'msr_xor': '00002000',
            'same_context': '1', 'register_policy': 'unmeasured',
        }
        for mode, path in [('raw-diff', 'fast'), ('raw-diff-slow', 'slow')]:
            with self.subTest(path=path):
                lines = self.run_case(mode).splitlines()
                raw, = [line for line in lines if 'event=raw-differences ' in line]
                fields = dict(token.split('=', 1) for token in raw.split()[1:])
                self.assertEqual({key: fields[key] for key in expected}, expected)
                operands, = [line for line in lines if 'event=rfi-operands ' in line]
                self.assertIn('expected_msr=0000d032 path='+path, operands)
                end, = [line for line in lines if 'event=end ' in line]
                self.assertIn('status=same-context-immediate-commit-observed', end)
                self.assertIn('postcommit_execution=unmeasured', end)
    def test_equal_active_cb_never_repairs_tcb_association(self):
        # Actual extracted producer's guarded Context reader must refuse an
        # inconsistent TCB+88 on either side, even if active CB stays equal.
        # These controls do not establish task continuity or register policy.
        for position in ('entry','return','persistent'):
            for suffix in ('','-slow'):
                mode=position+'-cb-mismatch'+suffix
                with self.subTest(mode=mode):
                    text=self.run_case(mode)
                    context=next(x for x in text.splitlines() if 'event=context ' in x)
                    raw=next(x for x in text.splitlines() if 'event=raw-differences ' in x)
                    self.assertIn('active_tcb=00011000 active_cb=00012000',context)
                    self.assertIn('active_tcb=00011000 active_cb=00012000',raw)
                    self.assertIn('tcb_cb=00014000 readable=0' if position!='return' else 'tcb_cb=00012000 readable=1',context)
                    self.assertIn('tcb_cb=00014000 readable=0' if position!='entry' else 'tcb_cb=00012000 readable=1',raw)
                    self.assertIn('register_policy=unmeasured',text)
                    self.assertIn('status=unmeasured',text)
                    self.assertNotIn('status=same-context-immediate-commit-observed',text)
                    self.assertIn('same_context=0',raw)

    def test_tcb_association_guard_mutant_is_detected(self):
        # An equal but contradictory TCB association would otherwise look
        # stable; remove the actual producer guard to prove the control kills it.
        inc=(ROOT/'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-wp4-dec-frame.inc').read_text()
        guard=' && c.tcb_cb==c.cb'
        self.assertEqual(inc.count(guard),1)
        mutant=self.render().replace('#include "ppc-wp4-dec-frame.inc"',inc.replace(guard,''))
        binary=self.compile(mutant,'mutant-no-tcb-association')
        for mode in ('persistent-cb-mismatch','persistent-cb-mismatch-slow'):
            with self.subTest(mode=mode):
                text=self.run_case(mode,binary)
                self.assertIn('tcb_cb=00014000 readable=1',text)
                self.assertIn('status=same-context-immediate-commit-observed',text)
                self.assertIn('register_policy=unmeasured',text)

    def test_fail_closed(self):
        for mode in ['depth','scope','serial','wrong-owner','wrong-registers','wrong-depth','unpublished','competing','identical','wrong-boundary','no-boundary','no-rfi','wrong-return','unresolved','changed','unreadable','unreadable-after']:
            with self.subTest(mode=mode):self.assertNotIn('status=same-context-immediate-commit-observed',self.run_case(mode))
    def test_gate_and_quota(self):
        self.assertNotIn('[WP4-DEC-FRAME]',self.run_case('off'))
        for mode in ['invalid','legacy']:self.assertIn('status=refused',self.run_case(mode))
        self.run_case('output')
        self.run_case('sink-cap')
        text=self.run_case('caps');self.assertIn('seq=104 ',text);self.assertNotIn('seq=105 ',text)
    def test_program_scope_and_competing_entry_coexistence(self):
        # Actual extracted TLS invalidation and common applier call both real
        # recorders. A program frame cannot survive a competing DEC or nesting.
        competing=self.run_case('program-competing')
        self.assertIn('[WP4-PROGRAM-WITNESS]',competing)
        self.assertIn('status=refused',competing)
        self.assertIn('status=same-context-immediate-commit-observed',competing)
        nested=self.run_case('program-scope')
        self.assertIn('reason=execution-scope-change',nested)
        self.assertIn('status=same-context-immediate-commit-observed',nested)

    def test_omitted_real_commits(self):
        mutants={'competing-first':dict(DELIVERY=self.parts['DELIVERY'].replace('apply_exception_entry(dec_plan);','apply_exception_entry(dec_plan); apply_exception_entry(dec_plan);')),
                 'entry-target':dict(DELIVERY='t.pc+=4;\n'+self.parts['DELIVERY']),
                 'entry-PC':dict(APPLY=self.parts['APPLY'].replace('pc() = plan.entry.pc;',';')),
                 'entry-SRR':dict(APPLY=self.parts['APPLY'].replace('srr0_reg() = plan.entry.srr0;',';')),
                 'fast-PC':dict(FAST=self.parts['FAST'].replace('pc() = next_pc;',';')),
                 'fast-MSR':dict(FAST=self.parts['FAST'].replace('regs().msr = next_msr;',';')),
                 'slow-PC':dict(SLOW=self.parts['SLOW'].replace('pc() = new_pc;',';')),
                 'slow-MSR':dict(SLOW=self.parts['SLOW'].replace('set_msr_architectural(new_msr);',';')),
                 'stale-token':dict(FAST=self.parts['FAST'].replace('rfi_after_active(dec_token,','rfi_after_active(dec_token+1,')),
                 'fast-post':dict(FAST=self.parts['FAST'].replace('if (dec_token) wp4_dec_frame::rfi_after_active(dec_token,regs_ptr());',';')),
                 'slow-post':dict(SLOW=self.parts['SLOW'].replace('if (dec_token) wp4_dec_frame::rfi_after_active(dec_token,regs_ptr());',';'))}
        for name,parts in mutants.items():
            with self.subTest(mutant=name):
                binary=self.compile(self.render(**parts),name);text=self.run_case('slow' if name.startswith('slow') else 'fast',binary)
                self.assertNotIn('status=same-context-immediate-commit-observed',text);self.assertIn('status=unmeasured' if name.endswith('post') else 'status=refused',text)

if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('--output',type=Path);args,rest=parser.parse_known_args();OUTPUT=args.output
    unittest.main(argv=[__file__]+rest)
