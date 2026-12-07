#!/usr/bin/env python3
"""Asset-free WP4 native operand/custody fixture; no ROM, media or guest boot."""
import argparse, json, os, re, subprocess
from pathlib import Path

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary',type=Path,required=True)
p.add_argument('--output',type=Path,required=True)
a=p.parse_args(); out=a.output.resolve();out.mkdir(parents=True,exist_ok=True)
root=Path(__file__).resolve().parents[1]
source=(root/'src/kpx_cpu/sheepshaver_glue.cpp').read_text()
body=source.split('sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip)\n{',1)[1]
assert body.index('wp4_context_native::note_fault();')<body.index('Screen_fault_handler(sip)'), 'fault custody misses an earlier recovery'
collector=(root/'src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text()
body=collector.split('void native_operand(',1)[1].split('\n}\n',1)[0]
assert 'regs->pc =' not in body, 'native observer must not publish a synthetic PC'
# Extract the production collector itself: the emitter fixture below replaces
# its sink, so this layer checks the owner/pointer/sequence/RFI joins separately.
def production(name, end):
    return collector.split(name,1)[1].split(end,1)[0]
nested='void context_nested()'+production('void context_nested()', '\nstatic bool context_ram_word')
operand='static void context_operand('+collector.rsplit('static void context_operand(',1)[1].split('\n// Native PC',1)[0]
native='void native_operand('+production('void native_operand(', '\nstatic void context_close')
close='static void context_close('+production('static void context_close(', '\n#endif')
fixture=r"""
#include "wp4_context_native.h"
#include "wp4_path_census.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
using uint32=uint32_t;
struct powerpc_registers { uint32 pc=0xdeadbeef,msr=0,sdr1=0,sprg[4]={},gpr[32]={}; };
static unsigned test_depth=1;
extern "C" unsigned ns_wp4_native_cpu_depth(const powerpc_registers *) { return test_depth; }
namespace wp4_ext_trial {
bool active=true,context_open=true,path_open=false;
uint32_t path_attempts_left=512,path_window_left=4;
static wp4_path_census::Sample path_sample;
static bool path_recording=false,path_cap_announced=false;
static wp4_context_return::Sample context_sample;
static uint16_t context_native_seen,context_native_refused;
static uint32_t context_refusal;
static bool context_entry_pending=false,handler_seen=true;
static unsigned vector_steps=3,context_receipts=0,deliveries=1;
static constexpr unsigned context_receipt_cap=128;
static powerpc_registers cpu,other,*owner=&cpu;
static constexpr uintptr_t VMBaseDiff=0x400000000000ull;
static constexpr uint32 kdp=0x10000,origin=0xf24fdc,from=0x20000,cb=0x22000,to=0x24000,first=0x26000,late=0x28000,pc=0x6806e1a0,sp=0x2a000;
static std::map<uint32,uint32> memory;
static uint32 ns_nk_live_kdp_base(uint32) { return kdp; }
static uint32 vm_wrap_address(uint32 address) { return address; }
static bool context_scope() { return true; }
static bool context_ram_word(uint32 address,uint32 &value) {
 auto i=memory.find(address);if(i==memory.end())return false;value=i->second;return true;
}
/* PRODUCTION */
static void reset() {
 context_sample={};context_sample.interrupted_pc=origin;
 path_sample={};path_recording=false;path_open=false;path_attempts_left=512;path_window_left=4;
 context_open=active=true;context_refusal=context_native_seen=context_native_refused=0;
 context_entry_pending=false;test_depth=1;cpu={};cpu.sprg[0]=kdp;memory.clear();
}
static void emit(int step,uint32 ea,uint32 value,powerpc_registers *who=&cpu,const void *pointer=nullptr,bool native=true) {
 memory[ea]=value;
 if(!pointer)pointer=(const void *)(VMBaseDiff+ea);
 auto s=wp4_context_return::sites[step];
 if(native)native_operand(who,(uint64_t(s.pc)<<32)|s.word,ea,value,pointer,0);
 else {who->pc=s.pc+4;context_operand(who,1,s.pc,s.word,ea,value,pointer,false);}
}
static void path_emit(int n,powerpc_registers *who=&cpu,const void *pointer=nullptr) {
 auto s=wp4_path_census::sites[n];
 const uint32 ea=n==0?from+0x64:n==1?first+0xfc:kdp+4;
 const uint32 value=n==0?0x800000:n==1?pc:sp;
 memory[ea]=value;if(!pointer)pointer=(const void *)(VMBaseDiff+ea);
 native_path_operand(who,(uint64_t(s.pc)<<32)|s.word,ea,value,pointer,0);
}
static void sequence(bool mixed=false) {
 using namespace wp4_context_return;
 emit(save_context,from+0x88,cb);emit(save_pc,cb+0xfc,origin);
 emit(select_context,to+0x88,first);emit(publish_task,kdp-8,to);
 emit(publish_initial,kdp-20,first);emit(publish_replacement,kdp-20,late);
 emit(replace_context,to+0x88,late);emit(load_pc,late+0xfc,pc);
 emit(load_sp,late+0x10c,sp);emit(publish_sp,kdp+4,sp,&cpu,nullptr,!mixed);
}
}
int main() {
 using namespace wp4_ext_trial;using namespace wp4_context_return;
 reset();sequence();assert(context_sample.agrees({pc,sp,to,late}));
 assert(context_sample.native_steps==0x3ff && !context_sample.interp_steps);
 assert(cpu.pc==0xdeadbeef);cpu.pc=pc;cpu.gpr[1]=sp;context_close(&cpu,0xf24524,true,false);
 reset();sequence(true);assert(context_sample.native_steps==0x1ff && context_sample.interp_steps==0x200);
 reset();emit(save_context,from+0x88,cb,&cpu,(const void *)(VMBaseDiff+from+0x8c));
 assert(context_sample.interrupted && context_native_refused==1 && (context_refusal&0x1000));
 reset();emit(save_context,from+0x88,cb,&other);assert(context_sample.interrupted && (context_refusal&0x100));
 reset();test_depth=2;emit(save_context,from+0x88,cb);assert(context_sample.interrupted && (context_refusal&0x200));
 reset();sequence();context_nested();assert(!context_sample.agrees({pc,sp,to,late}) && (context_refusal&0x8000));
 reset();emit(save_pc,cb+0xfc,origin);assert(context_sample.interrupted && (context_refusal&0x4000));
 reset();sequence();cpu.pc=pc;cpu.gpr[1]=sp;context_close(&cpu,0xf24528,true,false);
 reset();path_recording=true;path_emit(0);path_emit(1);path_emit(2);
 assert(!strcmp(path_sample.supplier(true,false,pc,sp,false),"fast-tail-suppliers-joined"));
 cpu.pc=pc;cpu.gpr[1]=sp;deliveries=1001;context_close(&cpu,0xf24524,true,false);
 reset();path_recording=true;emit(save_context,from+0x88,cb);path_emit(0);path_emit(1);path_emit(2);
 cpu.pc=pc;cpu.gpr[1]=sp;deliveries=1002;context_close(&cpu,0xf24524,true,false);
 reset();path_recording=true;path_emit(0);path_emit(2);
 assert(!strcmp(path_sample.supplier(true,false,pc,sp,false),"unknown"));
 reset();path_recording=true;path_emit(0,&other);assert(path_sample.invalid && (path_sample.refused&0x100));
 reset();path_recording=true;test_depth=2;path_emit(0);assert(path_sample.invalid && (path_sample.refused&0x200));
 reset();path_recording=true;context_nested();path_emit(0);assert(path_sample.invalid && (path_sample.refused&0x400));
 reset();path_recording=true;path_emit(0,&cpu,(const void *)(VMBaseDiff+from+0x68));assert(path_sample.refused&0x1000);
 reset();path_recording=true;path_emit(1);assert(path_sample.invalid);
 reset();path_recording=true;path_emit(0);path_emit(1);path_emit(2);cpu.pc=pc;cpu.gpr[1]=sp;
 deliveries=1010;context_close(&cpu,0xf24528,true,false);
 reset();path_recording=true;path_emit(0);path_emit(1);path_emit(2);cpu.pc=pc+4;cpu.gpr[1]=sp;
 deliveries=1011;context_close(&cpu,0xf24524,true,false);
 reset();path_recording=true;path_emit(0);path_emit(1);path_emit(2);cpu.pc=pc;cpu.gpr[1]=sp+4;
 deliveries=1012;context_close(&cpu,0xf24524,true,false);
 std::puts("extracted production native collector and census owner/depth/nested/pointer/RFI controls PASS");
}
""".replace('/* PRODUCTION */',nested+'\n'+operand+'\n'+native+'\n'+close)
source_path=out/'collector.cpp';source_path.write_text(fixture)
compiled=subprocess.run(['c++','-std=c++17','-I'+str(root/'src/include'),str(source_path),'-o',str(out/'collector')],capture_output=True,text=True, timeout=120)
(out/'collector-build.log').write_text(compiled.stdout+compiled.stderr)
assert compiled.returncode==0,compiled.stderr
checked=subprocess.run([str(out/'collector')],capture_output=True,text=True, timeout=30)
(out/'collector.log').write_text(checked.stdout+checked.stderr)
assert checked.returncode==0,checked.stdout+checked.stderr
def check_path_close_rows(stderr):
    rows={}
    for line in stderr.splitlines():
        if not line.startswith('[WP4-PATH] return '): continue
        row=dict(re.findall(r'(\w+)=([^\s]+)',line))
        assert row['seq'] not in rows, 'duplicate path receipt'
        rows[row['seq']]=row
    positive=rows['1001'];assert positive['supplier']=='fast-tail-suppliers-joined' and positive['scope']=='1'
    assert rows['1002']['form']=='ambiguous' and rows['1002']['supplier']=='unmeasured'
    wrong=rows['1010']
    assert wrong['rfi_pc']=='00f24528' and wrong['supplier']=='unmeasured' and wrong['scope']=='0', 'path RFI predicate omitted'
    pc=rows['1011'];assert pc['resume_pc']=='6806e1a4' and pc['loaded_pc']=='6806e1a0'
    assert pc['supplier']=='contradictory' and pc['scope']=='1', 'committed PC replaced by captured PC'
    sp=rows['1012'];assert sp['resume_sp']=='0002a004' and sp['loaded_sp']=='0002a000'
    assert sp['supplier']=='contradictory' and sp['scope']=='1', 'committed SP replaced by captured SP'
check_path_close_rows(checked.stderr)
print('extracted-production-collector PASS')
# Mutate copies of the actual new path-close expressions, not the portable
# supplier model or the original context-close result. Each must lose its own
# sequence-specific production receipt assertion above.
rfi='rfi_pc==0x00f24524u && context_scope() && kdp==regs->sprg[0]'
assert fixture.count(rfi)==1
pcwire='path_sample.supplier(path_scope,full,committed.pc,committed.sp,saturated)'
assert fixture.count(pcwire)==1
mutants=[
    ('path-rfi-predicate',fixture.replace(rfi,'true && context_scope() && kdp==regs->sprg[0]',1),'path RFI predicate omitted'),
    ('path-committed-pc',fixture.replace(pcwire,'path_sample.supplier(path_scope,full,path_sample.pc,committed.sp,saturated)',1),'committed PC replaced by captured PC'),
    ('path-committed-sp',fixture.replace(pcwire,'path_sample.supplier(path_scope,full,committed.pc,path_sample.sp,saturated)',1),'committed SP replaced by captured SP'),
]
mutation_receipts=[]
for label,mutant,expected_failure in mutants:
    cpp=out/(label+'.cpp');exe=out/label;cpp.write_text(mutant)
    build=subprocess.run(['c++','-std=c++17','-I'+str(root/'src/include'),str(cpp),'-o',str(exe)],capture_output=True,text=True, timeout=120)
    (out/(label+'-build.log')).write_text(build.stdout+build.stderr)
    assert build.returncode==0,(label,build.stderr)
    actual=subprocess.run([str(exe)],capture_output=True,text=True, timeout=30)
    (out/(label+'.log')).write_text(actual.stdout+actual.stderr)
    assert actual.returncode==0,(label,'wrong failure mode',actual.returncode)
    try:check_path_close_rows(actual.stderr)
    except AssertionError as error:
        assert str(error)==expected_failure,(label,'wrong assertion',str(error))
        mutation_receipts.append({'case':label,'outcome':'KILLED','production_receipt_assertion':str(error),'binary_exit':actual.returncode})
    else:raise AssertionError(label+' SURVIVED')
(out/'path-close-mutations.json').write_text(json.dumps(mutation_receipts,indent=2)+'\n')
print('production path RFI/committed-PC/committed-SP wiring mutants KILLED')
prefs=out/'private.prefs'; prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home=out/'home';home.mkdir(exist_ok=True)
env={k:v for k,v in os.environ.items() if not k.startswith('NS_')}
env.update(HOME=str(home),NS_USE_JIT='0',NS_TEST_HEX='60000000',NS_TEST_JIT='1',NS_TEST_DUMP='1',NS_TEST_JIT_WP4_CONTEXT_NATIVE='1')
def run(name,flag=None,mutant=None,real_fault=False,path=None):
    child=dict(env)
    if flag is not None: child['NS_WP4_EXT_CONTEXT']=flag
    if path is not None: child['NS_WP4_EXT_PATH_CENSUS']=path
    if mutant: child['NS_TEST_JIT_WP4_CONTEXT_MUTANT']=str(mutant)
    if real_fault: child['NS_TEST_FAULT_HANDLER']='1'
    r=subprocess.run([str(a.binary.resolve()),'--config',str(prefs)],env=child,capture_output=True,text=True,timeout=120)
    (out/(name+'.log')).write_text(r.stdout+r.stderr)
    passed=r.returncode==0 and '[JIT-WP4-CONTEXT-SELFTEST] PASS' in r.stderr
    if mutant:
        assert not passed and '[JIT-WP4-CONTEXT-CUSTODY]' in r.stderr, (name,r.returncode,r.stderr[-1500:])
    else:
        assert passed,(name,r.returncode,r.stderr[-3000:])
        if real_fault: assert '[JIT-WP4-CONTEXT-REAL-FAULT]' in r.stderr and 'traps=1' in r.stderr
        if path != '1' or flag != '1':
            controls=[line for line in r.stderr.splitlines() if line.startswith('[JIT-WP4-PATH-OFF-BYTES]')]
            assert len(controls)==3 and all('equal=1' in line for line in controls), 'off mode changed native bytes'
    print(name, 'MUTANT-KILLED' if mutant else 'PASS')
    return r.stderr
for label,flag in [('unset',None),('zero','0'),('nonliteral','yes'),('leading-zero','01'),('native','1')]: run(label,flag)
run('real-fault','1',real_fault=True)
for mask in (1,2,4): run('drop-'+str(mask),'1',mask)
run('path-alone',path='1')
for label,path in [('path-zero','0'),('path-nonliteral','yes'),('path-native','1')]: run(label,'1',path=path)
run('path-real-fault','1',real_fault=True,path='1')
read_mutant=run('path-drop-notification','1',1,real_fault=True,path='1')
assert '[JIT-WP4-PATH-REAL-LOAD-FAULT] traps=1 refusal=0 budget=0 FAIL' in read_mutant, 'actual read notification omission survived'
print('WP4 native: gate, actual compiler, direct/late joins, active-window suppression, bank and custody controls PASS')
