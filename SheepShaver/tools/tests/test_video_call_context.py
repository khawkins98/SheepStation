#!/usr/bin/env python3
"""Execute the display call ABI and native-ATI admission boundary (#2814)."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from source_audit import SourceAuditCase, read_source

ROOT = Path(__file__).resolve().parents[3]
VIDEO = ROOT / 'SheepShaver/src/video.cpp'


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]


# A hang guard for the small compiled harnesses below, not a performance bound:
# they are pure computation and finish in milliseconds. The old 5 s value timed
# out under host load (6 subTest ERRORs in one test-tools-ci run on 2026-11-06,
# `end_owner ... timed out after 5 seconds`), which scored contention as a
# regression. 60 s still stops a genuinely hung harness.
HARNESS_TIMEOUT_S = 60

class VideoCallContextTests(SourceAuditCase):
    def test_installed_native_thunk_binding_and_abi(self):
        source=read_source(ROOT/'SheepShaver/src/thunks.cpp')
        header=read_source(ROOT/'SheepShaver/src/include/thunks.h')
        enum=header[header.index('enum {'):header.index('\n};',header.index('enum {'))+3]
        macro_start=source.index('#define POWERPC_NATIVE_OP(')
        macro=source[macro_start:source.index('\n\n',macro_start)]
        globals=source[source.index('static uint32 get_resource_func;'):source.index('static void generate_powerpc_thunks(')]
        structs=source[source.index('struct native_op_t {'):source.index('bool ThunksInit(')]
        actual='\n'.join((macro,function(source,'uint32 NativeOpcode('),globals,
            function(source,'static void generate_powerpc_thunks('),structs,
            function(source,'bool ThunksInit('),function(source,'uint32 NativeFunction(')))
        harness=r'''
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <arpa/inet.h>
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using uint64=uint64_t;using int16=int16_t;using int32=int32_t;using uintptr=uintptr_t;
struct M68kRegisters;
#include "emul_op.h"
#include "xlowmem.h"
#define EMULATED_PPC 1
#define POWERPC_GET_RESOURCE_THUNKS 1
#define PL(X) htonl(X)
// Exercise the stock ThunksInit path and fail if it initializes the optional renderer.
static bool OpenGLSpikeEnabled() { return false; }
static void OpenGLSpikeInitialize() { std::abort(); }
static bool MachineProfileIsNewWorld() { return false; }
static bool MachineNativeDisplayEnabled() { return false; }
static void NQDInitResidentBridge() {}
static bool paired=false;
static bool NsVMHybridShortDeferRequested() { return paired; }
static unsigned char memory[65536];
struct SheepMem { static uint32 Reserve(uint32 n) { static uint32 cursor=0x100;uint32 p=cursor;cursor+=(n+3)&~3u;assert(cursor<sizeof memory);return p; } };
struct SheepRoutineDescriptor { SheepRoutineDescriptor(uint32,uint32) {} };
static void Host2Mac_memcpy(uint32 p,const void *data,uint32 size) { assert(p+size<=sizeof memory);memcpy(memory+p,data,size); }
static void WriteMacInt32(uint32 p,uint32 v) { assert(p+4<=sizeof memory);v=htonl(v);memcpy(memory+p,&v,4); }
static uint32 ReadMacInt32(uint32 p) { assert(p+4<=sizeof memory);uint32 v;memcpy(&v,memory+p,4);return ntohl(v); }
'''
        main=r'''
int main() {
 static_assert(NATIVE_OP_MAX<=64,"NativeOp field width");
 const int selectors[]={NATIVE_GET_RESOURCE,NATIVE_GET_1_RESOURCE,NATIVE_GET_IND_RESOURCE,NATIVE_GET_1_IND_RESOURCE,NATIVE_R_GET_RESOURCE};
 const uint32 targets[]={XLM_GET_RESOURCE,XLM_GET_1_RESOURCE,XLM_GET_IND_RESOURCE,XLM_GET_1_IND_RESOURCE,XLM_R_GET_RESOURCE};
 for(int enabled=0;enabled<2;++enabled) {
 paired=enabled;assert(ThunksInit());
 assert(native_op[NATIVE_OPENGL_SPIKE].func==0);
 if(!paired)
  assert(NativeFunction(NATIVE_GET_RESOURCE)==0x100+16*NATIVE_OPENGL_SPIKE);
 for(unsigned i=0;i<5;++i) {
  const uint32 p=NativeFunction(selectors[i]);
  assert(ReadMacInt32(p)==0x7c0802a6 && ReadMacInt32(p+4)==0x90010008);
  assert(ReadMacInt32(p+8)==0x9421ffbc); // unchanged 68-byte frame
  assert(ReadMacInt32(p+12)==0x90610038 && ReadMacInt32(p+16)==0x9081003c);
  if(!paired) {
   const uint32 expected[]={0x7c0802a6,0x90010008,0x9421ffbc,0x90610038,0x9081003c,
    0x80000000|targets[i],0x80402834,0x7c0903a6,0x4e800421,0x90610040,0x80610038,
    0xa881003e,0x80a10040,NativeOpcode(NATIVE_CHECK_LOAD_INVOC),0x80610040,
    0x8001004c,0x7c0803a6,0x38210044,0x4e800020};
   for(unsigned word=0;word<sizeof(expected)/sizeof(expected[0]);++word)
    assert(ReadMacInt32(p+word*4)==expected[word]);
   continue; // exact original guest wrapper in default/rollback mode
  }
  const uint32 before=NativeOpcode(i==2 || i==3?NATIVE_VM_HYBRID_BEFORE_INDEX:NATIVE_VM_HYBRID_BEFORE_ID);
  assert(!(before&0x1000) && ReadMacInt32(p+20)==before); // FN0, after saving arguments
  assert(ReadMacInt32(p+24)==(0x80000000|targets[i]));
  assert(ReadMacInt32(p+28)==0x80402834 && ReadMacInt32(p+32)==0x7c0903a6);
  assert(ReadMacInt32(p+36)==0x4e800421); // real old routine, no return bypass
  assert(ReadMacInt32(p+40)==0x90610040 && ReadMacInt32(p+44)==0x80610038);
  assert(ReadMacInt32(p+48)==0xa881003e && ReadMacInt32(p+52)==0x80a10040);
  assert(ReadMacInt32(p+56)==NativeOpcode(NATIVE_VM_HYBRID_CHECK_LOAD));
  assert(!(ReadMacInt32(p+56)&0x1000)); // paired post continues in the thunk
  assert(ReadMacInt32(p+60)==0x80610040 && ReadMacInt32(p+64)==0x8001004c);
  assert(ReadMacInt32(p+68)==0x7c0803a6 && ReadMacInt32(p+72)==0x38210044 && ReadMacInt32(p+76)==0x4e800020);
 }
 }
 // Existing selectors stay stable; new observation operations append only.
 assert(NATIVE_CHECK_LOAD_INVOC==28 && NATIVE_AUDIO_DISPATCH==40);
}
'''
        mutations=[('baseline',actual,True),
            ('legacy_post',actual.replace('NativeOpcode(paired?NATIVE_VM_HYBRID_CHECK_LOAD:NATIVE_CHECK_LOAD_INVOC)',
                'NativeOpcode(NATIVE_CHECK_LOAD_INVOC)',1),False),
            ('index_as_id',actual.replace('before_index=NativeOpcode(NATIVE_VM_HYBRID_BEFORE_INDEX)',
                'before_index=NativeOpcode(NATIVE_VM_HYBRID_BEFORE_ID)',1),False)]
        with tempfile.TemporaryDirectory() as directory:
            for name,code,expected in mutations:
                fixture=Path(directory)/(name+'.cpp');binary=Path(directory)/name
                fixture.write_text(harness+enum+'\n'+code+main)
                subprocess.run(['c++','-std=c++11','-I',str(ROOT/'SheepShaver/src/include'),str(fixture),'-o',str(binary)],check=True, timeout=120)
                result=subprocess.run([str(binary)],capture_output=True,text=True, timeout=30)
                self.assertEqual(result.returncode==0,expected,result.stderr)

    def test_actual_generated_thunk_authority_pairing(self):
        source=read_source(ROOT/'SheepShaver/src/rsrc_patches.cpp')
        actual=source[source.index('#include "vm_hybrid_install.h"'):source.index('static void ns_vm_state_report(')]
        harness=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using uint32=uint32_t;using int16=int16_t;
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
void check_load_invoc_with_vm_attempt(uint32,int16,uint32,uint64_t);
static int patched=0,case_mode=0;
'''
        main=r'''
static const uint32 ptch=FOURCC('p','t','c','h'),other=FOURCC('i','c','n','s');
void check_load_invoc_with_vm_attempt(uint32 type,int16 id,uint32 h,uint64_t attempt) {
 ++patched;
 if(type==ptch && id==420 && attempt && h) {
  ns_vm_hybrid_install.installed(attempt);
  assert(!NsVMHybridInstallToken()); // still inside the paired post
 }
 if(case_mode==1) NsVMHybridInstallReset();
 if(case_mode==2) {
  NsVMHybridInstallReset();auto fresh=NsVMHybridLoadBegin(ptch,420);
  ns_vm_hybrid_install.installed(fresh);
  NsVMHybridThunkBefore(ptch,-20641,0x1000,1,false); // identical tuple, different boot/frame serial
 }
 NsVMHybridLoadAbandon(attempt); // actual helper's refusal/return destructor
}
static uint64_t install() {
 NsVMHybridInstallReset();NsVMHybridThunkBefore(ptch,420,0x1000,1,false);
 assert(!NsVMHybridInstallToken());NsVMHybridThunkAfter(ptch,420,0x400,0x1000,1);
 uint64_t token=NsVMHybridInstallToken();assert(token);return token;
}
int main() {
 uint64_t first=install();
 NsVMHybridThunkBefore(ptch,-20641,0x1000,1,false);assert(!NsVMHybridInstallToken());
 NsVMHybridThunkBefore(other,1,0xf00,1,false);NsVMHybridThunkAfter(other,1,0x500,0xf00,1);
 NsVMHybridThunkBefore(ptch,8,0xe00,1,false);NsVMHybridThunkAfter(ptch,8,0x600,0xe00,1);
 NsVMHybridThunkAfter(ptch,-20641,0x700,0x1000,1);assert(NsVMHybridInstallToken()==first);
 NsVMHybridThunkBefore(ptch,420,0x1000,1,true);NsVMHybridThunkAfter(ptch,420,0x400,0x1000,1);assert(!NsVMHybridInstallToken());
 for(int fault=0;fault<9;++fault) {
  first=install();
  if(fault==0) NsVMHybridThunkAfter(ptch,-20641,0x700,0x1000,1); // unmatched post
  else if(fault==1) { NsVMHybridThunkBefore(ptch,-20641,0x1000,1,false);NsVMHybridThunkAfter(ptch,-20641,0x700,0x1004,1); }
  else if(fault==2) { NsVMHybridThunkBefore(ptch,-20641,0x1000,1,false);NsVMHybridThunkAfter(ptch,-20640,0x700,0x1000,1); }
  else if(fault==3) { NsVMHybridThunkBefore(ptch,-20641,0x1000,1,false);NsVMHybridThunkAfter(ptch,-20641,0x700,0x1000,2); }
  else if(fault==4) { NsVMHybridThunkBefore(ptch,-20641,0x1000,1,false);NsVMHybridThunkAfter(other,1,0x700,0x1000,1); }
  else if(fault==5) { NsVMHybridThunkBefore(ptch,-20641,0,1,false);NsVMHybridThunkAfter(ptch,-20641,0x700,0,1); }
  else if(fault==6) { for(int i=0;i<17;++i) NsVMHybridThunkBefore(ptch,-20641,0x1000-4*i,1,false);for(int i=16;i>=0;--i) NsVMHybridThunkAfter(ptch,-20641,0x700,0x1000-4*i,1); }
  else { NsVMHybridThunkBefore(ptch,-20641,0x1000,1,false);case_mode=fault==7?1:2;NsVMHybridThunkAfter(ptch,-20641,0x700,0x1000,1);case_mode=0; }
  assert(!NsVMHybridInstallToken());
  NsVMHybridThunkBefore(ptch,420,0x1000,1,false);NsVMHybridThunkAfter(ptch,420,0x400,0x1000,1);assert(!NsVMHybridInstallToken());
 }
 NsVMHybridInstallReset();NsVMHybridThunkBefore(ptch,420,0x1000,1,false);
 auto nested=NsVMHybridLoadBegin(ptch,420);assert(!nested); // deliberately reject native -> OP double ingress
 NsVMHybridThunkAfter(ptch,420,0x400,0x1000,1);assert(!NsVMHybridInstallToken());
 NsVMHybridInstallReset();NsVMHybridThunkBefore(ptch,420,0x1000,1,false);
 NsVMHybridThunkAfter(ptch,420,0,0x1000,1);assert(!NsVMHybridInstallToken()); // NULL/refused actual span never installs
 auto last=install();assert(last>first && patched>30);
 ns_vm_hybrid_thunk_serial=std::numeric_limits<uint64_t>::max();
 NsVMHybridInstallReset();auto exhausted=NsVMHybridLoadBegin(ptch,420);
 ns_vm_hybrid_install.installed(exhausted);assert(!NsVMHybridInstallToken()); // no wrap/reuse
}
'''
        with tempfile.TemporaryDirectory() as directory:
            anchor=' &&\n    ns_vm_hybrid_thunks[depth-1].serial==entry.serial'
            self.assertEqual(actual.count(anchor),1)
            for name,code,expected in [('baseline',actual,True),('reset_aba',actual.replace(anchor,''),False)]:
                fixture=Path(directory)/(name+'.cpp');binary=Path(directory)/name
                fixture.write_text(harness+code+main)
                subprocess.run(['c++','-std=c++11','-I',str(ROOT/'SheepShaver/src/include'),str(fixture),'-o',str(binary)],check=True, timeout=120)
                result=subprocess.run([str(binary)],capture_output=True,text=True, timeout=30)
                self.assertEqual(result.returncode==0,expected,result.stderr)

    def test_hybrid_install_authority_is_one_attempt_per_boot(self):
        program=r'''
#include <cassert>
#include "vm_hybrid_install.h"
int main() {
 NSVMHybridInstall w;
 assert(!w.token());auto first=w.begin();assert(first && !w.token());
 w.installed(first);assert(w.token()==first);
 w.abandon(first);assert(w.token()==first); // completed scope destructor
 assert(!w.begin() && !w.token()); // even another successful load cannot regrant
 w.installed(first);assert(!w.token());
 w.reset();auto second=w.begin();assert(second>first);w.abandon(second);
 assert(!w.token() && !w.begin()); // unresolved/span/signature failure is sticky
 w.reset();auto third=w.begin();assert(third>second);
 w.reset();w.installed(third);assert(!w.token()); // reset while a load was pending
 assert(!w.begin()); // stale completion taints new boot, conservatively
 w.reset();auto fourth=w.begin();assert(fourth>third);
 assert(!w.begin());w.installed(fourth);assert(!w.token()); // reentrant load
 w.reset();w.unknown();assert(!w.begin()); // named/indexed/legacy opportunity
 w.reset();auto fifth=w.begin();w.installed(fifth);assert(w.token()==fifth);
 w.unknown();assert(!w.token() && !w.begin());
 w.reset();auto sixth=w.begin();assert(sixth>fifth);w.installed(sixth);assert(w.token()==sixth);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            fixture=Path(directory)/'hybrid.cpp';binary=Path(directory)/'hybrid'
            fixture.write_text(program)
            subprocess.run(['c++','-std=c++11','-I',str(ROOT/'SheepShaver/src/include'),str(fixture),'-o',str(binary)],check=True, timeout=120)
            subprocess.run([str(binary)],check=True, timeout=30)
        resource=read_source(ROOT/'SheepShaver/src/rsrc_patches.cpp')
        native=function(read_source(ROOT/'SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp'),
                        'inline void sheepshaver_cpu::get_resource(')
        self.assertLess(native.index('NSVMHybridLoadScope'),native.index('execute_ppc('))
        self.assertIn('check_load_invoc_with_vm_attempt(type,id,handle,vm_load.attempt)',native)
        emulop=read_source(ROOT/'SheepShaver/src/emul_op.cpp')
        checkload=emulop[emulop.index('case OP_CHECKLOAD:'):emulop.index('case OP_CHECKLOAD:')+12000]
        self.assertLess(checkload.index('NSVMHybridLoadScope'),checkload.index('VideoServiceDynamicModeFromCheckLoad'))
        self.assertLess(checkload.index('VideoServiceDynamicModeFromCheckLoad'),checkload.index('r->a[7] += 4'))
        self.assertIn('NsVMHybridInstallReset();',function(emulop,'extern "C" void EmulOpResetGuestServices('))
        load=function(resource,'void check_load_invoc_with_vm_attempt(')
        self.assertLess(load.index('struct Abandon'),load.index('if (h == 0)'))
        self.assertIn('NsVMHybridLoadUnknown(type,"named")',function(resource,'void named_check_load_invoc('))

    def test_pre_end_override_is_strict_and_cached(self):
        actual=function(read_source(ROOT/'SheepShaver/src/rsrc_patches.cpp'),'bool NsVMHybridShortDeferRequested(')
        actual+='\n'+function(read_source(VIDEO),'static uint32 dm_end_defer_ticks(')
        program='#include <cstdint>\n#include <cstdlib>\n#include <cstring>\n#include <cstdio>\nusing uint32=uint32_t;\n'+actual+'\nint main(){printf("%u %u\\n",dm_end_defer_ticks(),NsVMHybridShortDeferRequested()?60u:300u);setenv("NS_DM_END_DEFER_TICKS","300",1);printf("%u %u\\n",dm_end_defer_ticks(),NsVMHybridShortDeferRequested()?60u:300u);}'
        with tempfile.TemporaryDirectory() as directory:
            fixture=Path(directory)/'defer.cpp';binary=Path(directory)/'defer'
            fixture.write_text(program)
            subprocess.run(['c++','-std=c++11',str(fixture),'-o',str(binary)],check=True, timeout=120)
            for value in (None,'60','300','','0','1','59','61','060','60x',' 60','300x'):
                env={k:v for k,v in os.environ.items() if k!='NS_DM_END_DEFER_TICKS'}
                if value is not None:env['NS_DM_END_DEFER_TICKS']=value
                expected='60' if value=='60' else '300'
                result=subprocess.run([str(binary)],env=env,capture_output=True,text=True,check=True, timeout=30)
                self.assertEqual(result.stdout,f'{expected} {expected}\n{expected} {expected}\n')

    def test_native_end_diagnostic_has_explicit_provenance_and_override_zero(self):
        source = read_source(VIDEO)
        enum_start = source.index('enum DMEndValidatedKind ')
        enum = source[enum_start:source.index(';', enum_start)+1]
        actual = "\n".join(function(source, name) for name in (
            'static bool native_ati_resize_supported(',
            'static bool dm_end_kind_supported(', 'static int dm_end_irq_mode(',
            'static int dm_nested_interrupt_override(', 'bool VideoNativeDMNestedInterrupts('))
        cpu = read_source(ROOT / 'SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp')
        actual += '\n' + function(cpu, 'static ExcDecision dm_end_nk_ext_decision(')
        harness = r'''
#include <atomic>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include "exc_inject.h"
using uint32=uint32_t;
struct { bool active=false; } dm_probe_snapshot;
static std::atomic<bool> diagnostic_ati_live{false};
static bool ns_dm_end_call_active=false, ns_dm_end_irq_active=false, native_dm_resize_call_active=false;
static bool qualified_ps=false, newworld=false, supported_rom=false, ati_probe=false;
static bool MachineAtiRage128PsIdentityEnabled() { return qualified_ps; }
static bool MachineProfileIsNewWorld() { return newworld; }
static bool RomCompatIsV0228() { return supported_rom; }
static bool MachineAtiDisplayProbeEnabled() { return ati_probe; }
'''
        main = r'''
int main(int argc,char **argv) {
 assert(argc==4);int flags=atoi(argv[1]);
 ns_dm_end_call_active=flags&1;ns_dm_end_irq_active=ns_dm_end_call_active && dm_end_irq_mode()>=0;dm_probe_snapshot.active=flags&2;
 native_dm_resize_call_active=flags&4;qualified_ps=flags&8;
 diagnostic_ati_live.store(flags&16);newworld=flags&32;
 supported_rom=flags&64;ati_probe=flags&128;
 deferred_dm_end_kind=static_cast<DMEndValidatedKind>(atoi(argv[2]));
 const bool allowed=bool(atoi(argv[3]));
 assert(VideoNativeDMNestedInterrupts()==allowed);
 // Compose the actual NK CPU helper with the actual video qualification gate.
 for(int pending=0;pending<=1;++pending) for(int depth=1;depth<=3;++depth)
  for(int ee=0;ee<=1;++ee) for(int published=0;published<=1;++published) {
   const auto got=dm_end_nk_ext_decision(pending,depth,ee?0x8000:0,published?0x00f14880:0);
   if(!pending) assert(got==EXC_DECIDE_NONE);
   else if(depth==3 || (depth==2 && !(ns_dm_end_call_active && allowed && published)))
    assert(got==EXC_DECIDE_DEFER_DEPTH);
   else if(!ee) assert(got==EXC_DECIDE_DEFER_EE);
   else assert(got==EXC_DECIDE_DELIVER);
  }
}
'''
        with tempfile.TemporaryDirectory() as directory:
            fixture=Path(directory)/'end_gate.cpp';binary=Path(directory)/'end_gate'
            fixture.write_text(harness+enum+'\nstatic DMEndValidatedKind deferred_dm_end_kind=DM_END_NONE;\n'+actual+main)
            subprocess.run(['c++','-std=c++11','-I',str(ROOT/'SheepShaver/src/include'),str(fixture),str(ROOT/'SheepShaver/src/machine/exc_core.cpp'),'-o',str(binary)],check=True, timeout=120)
            base={k:v for k,v in os.environ.items() if k not in ('NS_DM_END_IRQ_DIAGNOSTIC','NS_DM_NESTED_INTERRUPTS','NS_DM_DIAGNOSTIC_ID')}
            # Separate processes keep environment-cache semantics faithful to a boot.
            cases=[]
            for flags,kind in ((249,1),(97,2)):
                cases += [(flags,kind,None,None,1),(flags,kind,'0',None,0),
                    (flags,kind,'1',None,1),(flags,kind,'1','0',0),
                    (flags&~1,kind,'1',None,0),(flags,0,'1',None,0),
                    (flags,3,'1',None,0),(flags&~32,kind,'1',None,0),
                    (flags&~64,kind,'1',None,0)]
            cases += [(249&~8,1,'1',None,0),(249&~16,1,'1',None,0),
                (97|128,2,'1',None,0),(97|16,2,'1',None,0),
                (254,0,None,None,1),(250,0,None,None,0),
                (98,2,'1',None,0),(102,2,'1','1',0)]
            for flags,kind,mode,override,expected in cases:
                with self.subTest(flags=flags,kind=kind,mode=mode,override=override):
                    env=base.copy()
                    if mode is not None: env['NS_DM_END_IRQ_DIAGNOSTIC']=mode
                    if override is not None: env['NS_DM_NESTED_INTERRUPTS']=override
                    subprocess.run([str(binary),str(flags),str(kind),str(expected)],env=env,check=True, timeout=30)

    def test_actual_end_poll_counts_sources_only_inside_stage(self):
        source = read_source(VIDEO)
        actual = function(source, 'void VideoNativeDMEndIRQPoll(') + '\n' + function(source, 'void VideoNativeDMEndIRQExtPoll(')
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
using uint32=uint32_t;using uint64=uint64_t;
static bool ns_dm_end_irq_active=false,end_irq_watchdog=false;
static uint64 end_irq_sequence=0,end_irq_started=0,end_irq_polls=0,end_irq_eligible=0,end_irq_deferred=0;
static uint64 end_irq_delivered_dec=0,end_irq_delivered_ext=0;
static uint64 end_irq_pending_dec=0,end_irq_pending_ext=0,end_irq_pending_both=0;
static uint64 end_ext_polls=0,end_ext_pending=0,end_ext_depth2=0,end_ext_ee=0;
static uint64 end_ext_route_checks=0,end_ext_route_resolved=0,end_ext_deferred_depth=0,end_ext_deferred_ee=0,end_ext_admitted=0;
static bool end_ext_watchdog=false;
static void dm_end_ext_summary(const char *) {}
static int deferred_dm_end_kind=0;
static int dm_end_irq_mode() { return 0; }
static const char *dm_end_kind_name(int) { return "default"; }
static uint64 display_resize_now() { return 1; }
'''
        main = r'''
int main() {
 VideoNativeDMEndIRQPoll(2,0,0x8000,true,1,1,true);
 assert(!end_irq_polls && !end_irq_pending_both);
 ns_dm_end_irq_active=true;
 VideoNativeDMEndIRQPoll(2,0,0x8000,true,1,0,true);
 VideoNativeDMEndIRQPoll(2,0,0x8000,true,0,1,false);
 VideoNativeDMEndIRQPoll(2,0,0x8000,true,1,1,true);
 // Source presence counts do not claim published-route or EE qualification.
 VideoNativeDMEndIRQPoll(1,0,0,false,1,1,true);
 VideoNativeDMEndIRQPoll(2,0,0x8000,true,0,0,false);
 assert(end_irq_polls==5 && end_irq_pending_dec==3 && end_irq_pending_ext==3);
 assert(end_irq_pending_both==2 && end_irq_eligible==3 && end_irq_deferred==2);
 assert(!end_irq_delivered_dec && !end_irq_delivered_ext);
 ns_dm_end_irq_active=false;
 VideoNativeDMEndIRQPoll(2,0,0x8000,true,1,1,true);
 assert(end_irq_polls==5 && end_irq_pending_both==2);
 VideoNativeDMEndIRQExtPoll(2,0x8000,true,true,true,true,false,false);
 assert(!end_ext_polls);
 ns_dm_end_irq_active=true;
 VideoNativeDMEndIRQExtPoll(2,0x8000,true,true,true,false,false,true);
 VideoNativeDMEndIRQExtPoll(2,0,true,true,false,true,false,false);
 VideoNativeDMEndIRQExtPoll(2,0,true,true,true,false,true,false);
 VideoNativeDMEndIRQExtPoll(3,0x8000,true,false,false,true,false,false);
 VideoNativeDMEndIRQExtPoll(2,0x8000,false,false,false,false,false,false);
 assert(end_ext_polls==5 && end_ext_pending==4 && end_ext_depth2==3 && end_ext_ee==2);
 assert(end_ext_route_checks==3 && end_ext_route_resolved==2);
 assert(end_ext_deferred_depth==2 && end_ext_deferred_ee==1 && end_ext_admitted==1);
 assert(!end_irq_delivered_ext && end_irq_polls==5); // Neither admission nor EXT polls double-count DEC/delivery.

}
'''
        with tempfile.TemporaryDirectory() as directory:
            fixture=Path(directory)/'end_polls.cpp';binary=Path(directory)/'end_polls'
            fixture.write_text(harness+actual+main)
            subprocess.run(['c++','-std=c++11',str(fixture),'-o',str(binary)],check=True, timeout=120)
            subprocess.run([str(binary)],check=True,timeout=HARNESS_TIMEOUT_S)

    def test_actual_finisher_owner_binding_and_collection_off(self):
        source = read_source(VIDEO)
        enum_start=source.index('enum DMEndValidatedKind ')
        enum=source[enum_start:source.index(';',enum_start)+1]
        owner_start=source.index('struct DMEndOwner {')
        owner=source[owner_start:source.index('\n};',owner_start)+3]
        helpers='\n'.join(function(source,name) for name in (
            'static bool native_ati_resize_supported(', 'static bool dm_end_kind_supported(',
            'static const char *dm_end_kind_name(', 'static int dm_end_irq_mode(',
            'static bool dm_end_owner_ram(', 'static DMEndOwner dm_end_owner_snapshot(',
            'static bool dm_end_owner_matches(', 'static uint32 dm_end_defer_ticks('))
        helpers=function(read_source(ROOT/'SheepShaver/src/rsrc_patches.cpp'),'bool NsVMHybridShortDeferRequested(')+'\n'+helpers
        counters=source[source.index('static uint64 end_irq_sequence='):source.index('\nbool VideoNativeDMNestedInterrupts(')]
        gate=function(source,'bool VideoNativeDMNestedInterrupts(')
        finisher=function(source,'static bool finish_deferred_dm_transaction(')
        harness=r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using uint64=uint64_t;using int16=int16_t;
static const uint32 RAMBase=0,RAMSize=8192,LMEM_MAIN_DEVICE=0x8a4,kDynamicModeCooldownTicks=300;
static const int noErr=0,NS_RESIZE_COMPLETING=1,NS_RESIZE_DEFERRED=2;
static uint8 memory[RAMSize];
static uint32 ReadMacInt32(uint32 p) { assert(p+4<=RAMSize);return (uint32(memory[p])<<24)|(uint32(memory[p+1])<<16)|(uint32(memory[p+2])<<8)|memory[p+3]; }
static uint16 ReadMacInt16(uint32 p) { assert(p+2<=RAMSize);return (memory[p]<<8)|memory[p+1]; }
static void WriteMacInt16(uint32 p,uint16 v) { assert(p+2<=RAMSize);memory[p]=v>>8;memory[p+1]=v; }
static void WriteMacInt32(uint32 p,uint32 v) { WriteMacInt16(p,v>>16);WriteMacInt16(p+2,v); }
static bool ns_dm_end_call_active=false,ns_dm_end_irq_active=false,native_dm_resize_call_active=false;
static std::atomic<bool> diagnostic_ati_live{false};
struct { bool active=false; } dm_probe_snapshot;
static bool native=false;
static bool MachineAtiRage128PsIdentityEnabled() { return native; }
static bool MachineProfileIsNewWorld() { return true; }
static bool RomCompatIsV0228() { return true; }
static bool MachineAtiDisplayProbeEnabled() { return native; }
static uint32 deferred_dm_proc_area=0x1000,deferred_dm_display_state=0x12345678;
static uint32 deferred_dm_set_ticks=100,deferred_dm_caller_a5=0xabcdef12,deferred_dm_begin_seam=0;
static uint32 dynamic_mode_last_switch_ticks=0;
static int16 deferred_dm_set_err=0;
static bool deferred_dm_finishing=false,deferred_dm_short_candidate=false;
static uint32 deferred_dm_confirmed_sequence=0;
static uint64 deferred_dm_install_token=0,install_token=1;
static uint64 NsVMHybridInstallToken() { return install_token; }
static uint32 ns_m18_vm_shadow_active_flag=0;
static bool restore=false;static int outer_depth=1;
static int ns_checkpoint_restore_armed() { return restore; }
static int NsDisplayResizeOuterDepth() { return outer_depth; }
static int clocks=0,ended=0,disposed=0,finished=-1;
static uint64 display_resize_now() { ++clocks;return 1; }
static unsigned controller_sequence=1;
struct Resize { int phase=NS_RESIZE_DEFERRED;unsigned sequence=controller_sequence;uint64 begin_us=0,confirmed_us=0,begin_return_us=0,set_return_us=0,end_enter_us=0; };
struct Control { void step(int,uint64) {} Resize snapshot() { return Resize(); } void finish(int e,uint64) { finished=e; } } display_resize_control;
struct { int viXsize=800,viYsize=600; } VModes[1];
static int cur_mode=0;
struct M68kRegisters { uint32 d[8],a[8]; };
static bool expected_owner=false,expected_collection=false,expected_admission=false;
static int16 call_dm_one_long(uint32,uint16,uint32,uint32,uint32 *);
static void Execute68kTrap(uint16,M68kRegisters *);
'''
        main=r'''
static int16 call_dm_one_long(uint32 p,uint16 selector,uint32 state,uint32 a5,uint32 *output_a5) {
 ++ended;assert(p==0x1000 && selector==0x0207 && state==0x12345678 && a5==0xabcdef12);
 assert(ns_dm_end_call_active==expected_owner && ns_dm_end_irq_active==expected_collection);
 assert(VideoNativeDMNestedInterrupts()==expected_admission);
 assert(bool(output_a5)==expected_collection);if(output_a5) *output_a5=a5;
 // The real hook bodies must do no collection or clock work when absent.
 VideoNativeDMEndIRQPoll(2,0,0x8000,true,1,1,true);
 VideoNativeDMEndIRQExtPoll(2,0x8000,true,true,true,true,false,false);
 VideoNativeDMEndIRQDelivered(2,2,0,0,0);
 return 0;
}
static void Execute68kTrap(uint16 trap,M68kRegisters *r) {
 ++disposed;assert(trap==0xa01f && r->a[0]==0x1000 && r->a[5]==0xabcdef12);
 assert(!ns_dm_end_call_active && !ns_dm_end_irq_active && !deferred_dm_owner.valid);
}
int main(int argc,char **argv) {
 assert(argc==6);native=atoi(argv[1])==1;diagnostic_ati_live.store(native);
 deferred_dm_end_kind=native?DM_END_PS:DM_END_DEFAULT;
 const int fault=atoi(argv[2]);
 const int16 refnum=native?-51:0;
 WriteMacInt32(LMEM_MAIN_DEVICE,0x100);WriteMacInt32(0x100,0x200);WriteMacInt16(0x200,uint16(refnum));
 deferred_dm_owner=dm_end_owner_snapshot(0x100,deferred_dm_end_kind);assert(deferred_dm_owner.valid);
 switch(fault) {
 case 0:break;
 case 1:WriteMacInt32(0x100,0x300);WriteMacInt16(0x300,uint16(refnum));break; // legitimate record relocation
 case 2:WriteMacInt32(LMEM_MAIN_DEVICE,0x104);WriteMacInt32(0x104,0x200);break;
 case 3:WriteMacInt16(0x200,uint16(refnum+1));break;
 case 4:WriteMacInt32(0x100,RAMSize-1);break; // record read would run off RAM
 case 5:WriteMacInt32(LMEM_MAIN_DEVICE,RAMSize-2);break; // Handle read would run off RAM
 case 6:deferred_dm_owner.valid=false;break;
 case 7:deferred_dm_owner.handle=0;break;
 case 8:deferred_dm_end_kind=DM_END_NONE;break;
 case 9:deferred_dm_owner.refnum=refnum+1;break;
 case 10:WriteMacInt32(0x100,0x300);WriteMacInt16(0x300,0);break;
 default:assert(false);
 }
 expected_owner=fault<=1 || (!native && fault==10);
 const bool explicit_mode=strcmp(argv[3],"absent")!=0;
 expected_collection=explicit_mode && fault!=8;
 expected_admission=expected_owner && strcmp(argv[3],"0") && strcmp(argv[4],"0");
 const int fast=atoi(argv[5]);
 WriteMacInt16(0x0b78,fast==10?0xfffe:0xfd8a);
 deferred_dm_short_candidate=fast!=0 && fast!=7;
 deferred_dm_confirmed_sequence=fast?1:0;deferred_dm_install_token=fast?1:0;
 if(fast==2) controller_sequence=2;
 if(fast==3) install_token=2;
 if(fast==4) ns_m18_vm_shadow_active_flag=1;
 if(fast==5) restore=true;
 if(fast==6) outer_depth=2;
 if(fast==8) deferred_dm_install_token=0;
 if(fast==9) deferred_dm_set_ticks=0xffffffc4u;
 const bool shortened=(fast==1 || fast==9) && expected_owner && expected_admission;
 WriteMacInt32(0x16a,deferred_dm_set_ticks+59);
 assert(finish_deferred_dm_transaction(0x55555555,true));assert(!ended && !disposed && !clocks);
 WriteMacInt32(0x16a,deferred_dm_set_ticks+(shortened?60:299));
 if(!shortened) {
  assert(finish_deferred_dm_transaction(0x55555555,true));assert(!ended && !disposed && !clocks);
  WriteMacInt32(0x16a,deferred_dm_set_ticks+300);
 }
 assert(finish_deferred_dm_transaction(0x55555555,true));
 assert(ended==1 && disposed==1 && finished==0); // mismatch must not skip or forge End
 assert(!deferred_dm_proc_area && !deferred_dm_finishing && deferred_dm_end_kind==DM_END_NONE);
 assert(clocks==(expected_collection?3:2)); // existing step/finish clocks only when absent
 assert(end_irq_sequence==unsigned(expected_collection));
 assert(end_irq_polls==unsigned(expected_collection) && end_ext_polls==unsigned(expected_collection));
 assert(end_irq_delivered_ext==unsigned(expected_collection));
 assert(!end_irq_watchdog && !end_ext_watchdog);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            fixture=Path(directory)/'end_owner.cpp';binary=Path(directory)/'end_owner'
            fixture.write_text(harness+enum+'\nstatic DMEndValidatedKind deferred_dm_end_kind=DM_END_NONE;\n'+owner+
                '\nstatic DMEndOwner deferred_dm_owner;\n'+helpers+counters+gate+finisher+main)
            subprocess.run(['c++','-std=c++11',str(fixture),'-o',str(binary)],check=True, timeout=120)
            base={k:v for k,v in os.environ.items() if k not in ('NS_DM_END_IRQ_DIAGNOSTIC','NS_DM_NESTED_INTERRUPTS','NS_DM_DIAGNOSTIC_ID','NS_DM_END_DEFER_TICKS')}
            for kind in (1,2):
                for fault in range(11):
                    for mode,override in (('absent','absent'),('0','absent'),('1','absent'),('absent','0')):
                        with self.subTest(kind=kind,fault=fault,mode=mode,override=override):
                            env=base.copy()
                            if mode!='absent':env['NS_DM_END_IRQ_DIAGNOSTIC']=mode
                            if override!='absent':env['NS_DM_NESTED_INTERRUPTS']=override
                            for fast in range(11):
                                fast_env=env.copy()
                                fast_env['NS_DM_END_DEFER_TICKS']='300' if fast==0 else '60'
                                result=subprocess.run([str(binary),str(kind),str(fault),mode,override,str(fast)],env=fast_env,capture_output=True,text=True,timeout=HARNESS_TIMEOUT_S)
                                self.assertEqual(result.returncode,0,result.stderr)
                                self.assertIn('selected_wait='+('60' if fast in (1,9) and (fault<=1 or (kind==2 and fault==10)) and mode!='0' and override!='0' else '300'),result.stderr)
                                if mode=='absent':self.assertNotIn('[ATI-DM-END-',result.stderr)

    def test_actual_stub_preserves_caller_world_and_ati_blocks_generated_ids(self):
        source = read_source(VIDEO)
        parts = [function(source, name) for name in (
            'static uint32 dm_caller_a5(',
            'static int16 call_dm_one_long(',
            'static bool native_ati_resize_supported(',
            'bool VideoDynamicModeEnabled(',
            'void VideoRequestDynamicMode(',
            'void VideoNotifyNativeAtiLive(',
        )]
        harness = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
using uint32 = uint32_t;
using uint16 = uint16_t;
using uint8 = uint8_t;
using int16 = int16_t;
struct M68kRegisters { uint32 d[8], a[8]; };
constexpr uint16 M68K_RTS = 0x4e75;
static uint8 memory[4096];
static uint32 captured_a5;
static std::atomic<bool> diagnostic_ati_live(false);
static std::atomic<uint32> dynamic_mode_request(0);
static bool qualified_ps = false, supported_rom = true, newworld = true;
static bool MachineAtiRage128PsIdentityEnabled() { return qualified_ps; }
static bool MachineProfileIsNewWorld() { return newworld; }
static bool RomCompatIsV0228() { return supported_rom; }
static bool PrefsFindBool(const char *) { return true; }
static void Host2Mac_memcpy(uint32 p, const void *s, unsigned n) { std::memcpy(memory+p,s,n); }
static void WriteMacInt16(uint32 p, uint16 v) { memory[p]=v>>8; memory[p+1]=v; }
static void WriteMacInt32(uint32 p, uint32 v) { WriteMacInt16(p,v>>16); WriteMacInt16(p+2,v); }
static uint32 read32(uint32 p) { return (uint32(memory[p])<<24)|(uint32(memory[p+1])<<16)|(uint32(memory[p+2])<<8)|memory[p+3]; }
static void Execute68k(uint32 p, M68kRegisters *r) {
    captured_a5 = r->a[5];
    assert(memory[p] == 0x55 && memory[p+1] == 0x4f);
    assert(read32(p+4) == 0x12345678);
    assert(memory[p+10] == 0x02 && memory[p+11] == 0x06);
    r->d[0] = uint32(-50);
    r->a[5] ^= 0x1234; // Actual returned A5 is a separate observation.
}
'''
        checks = r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    if (std::strcmp(argv[1], "unset")) setenv("NS_DM_CALLER_A5", argv[1], 1);
    else unsetenv("NS_DM_CALLER_A5");
    const uint32 caller = 0x0f12f6ce;
    const uint32 applied = dm_caller_a5(caller);
    assert(applied == (std::strcmp(argv[1], "0") ? caller : 0));
    uint32 returned_a5=0;
    assert(call_dm_one_long(0x100, 0x0206, 0x12345678, applied, &returned_a5) == -50);
    assert(returned_a5 == (applied ^ 0x1234));
    assert(captured_a5 == applied);
    setenv("NS_DYNAMIC_RESIZE", "1", 1);
    assert(VideoDynamicModeEnabled());
    VideoRequestDynamicMode(800,600);
    assert(dynamic_mode_request.load() == ((800u<<16)|600u));
    VideoNotifyNativeAtiLive();
    assert(!VideoDynamicModeEnabled());
    assert(dynamic_mode_request.load() == 0);
    VideoRequestDynamicMode(1024,768);
    assert(dynamic_mode_request.load() == 0);
    qualified_ps = true;
    assert(VideoDynamicModeEnabled());
    VideoRequestDynamicMode(1024,768);
    VideoNotifyNativeAtiLive();
    assert(dynamic_mode_request.load() == ((1024u<<16)|768u));
    supported_rom = false;
    assert(!VideoDynamicModeEnabled());
    supported_rom = true;
    newworld = false;
    assert(!VideoDynamicModeEnabled());
}
'''
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / 'video_call_context.cpp'
            binary = Path(directory) / 'video_call_context'
            fixture.write_text(harness + '\n'.join(parts) + checks)
            compiled = subprocess.run(['c++','-std=c++11',str(fixture),'-o',str(binary)], capture_output=True,text=True, timeout=120)
            self.assertEqual(compiled.returncode,0,compiled.stderr)
            for value in ('unset','1','0'):
                with self.subTest(caller_a5=value):
                    subprocess.run([str(binary),value],check=True,timeout=HARNESS_TIMEOUT_S)

    def test_approved_native_row_is_fresh_and_never_a_fallback_catalogue(self):
        source = read_source(VIDEO)
        start = source.index('class NativeDisplayStatus {')
        actual = source[start:source.index('\n};', start) + 3]
        definitions = read_source(ROOT / 'SheepShaver/src/include/video_defs.h').replace('#include "macos_util.h"', '')
        io = read_source(ROOT / 'SheepShaver/src/include/macos_util.h', encoding='latin-1')
        start = io.index('enum {\t// IOParam struct')
        io = io[start:io.index('\nenum {\t// DrvSts struct', start)]
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t;
using uint64=uint64_t; using int16=int16_t; using int32=int32_t;
struct M68kRegisters { uint32 d[8],a[8]; };
static uint8 memory[65536];
static const uint32 RAMBase=0, RAMSize=sizeof(memory), LMEM_MAIN_DEVICE=0x8a4;
static const int noErr=0;
static uint16 ReadMacInt16(uint32 p) { assert(p+2<=RAMSize); return (memory[p]<<8)|memory[p+1]; }
static uint32 ReadMacInt32(uint32 p) { return (uint32(ReadMacInt16(p))<<16)|ReadMacInt16(p+2); }
static void WriteMacInt16(uint32 p,uint16 v) { assert(p+2<=RAMSize); memory[p]=v>>8;memory[p+1]=v; }
static void WriteMacInt32(uint32 p,uint32 v) { WriteMacInt16(p,v>>16);WriteMacInt16(p+2,v); }
static void Mac_memset(uint32 p,int v,unsigned n) { assert(p+n<=RAMSize);memset(memory+p,v,n); }
static void Execute68kTrap(uint16,M68kRegisters*);
'''
        plan = function(source, 'static NSResizePhase plan_console_resize(')
        plan_stubs = r'''
#include <atomic>
#include "display_resize_control.h"
#include "display_modes.h"
static bool VideoDynamicModeEnabled() { return true; }
static bool MachineAtiDisplayProbeEnabled() { return true; }
static bool native_ati_resize_supported() { return true; }
static std::atomic<bool> diagnostic_ati_live{true};
static const int kDynamicModeHysteresis=64,DIS_INVALID=-1;
struct VideoInfo { int viType; uint32 viAppleID,viAppleMode,viXsize,viYsize; };
static VideoInfo VModes[1]={{DIS_INVALID,0,0,0,0}};
static int cur_mode=0;
static uint32 max_depth(uint32) { return 133; }
int NSDisplayNearestMode(const NSDisplayModeEntry*,int,int,int) { return -1; }
'''
        driver = r'''
static int fault=0, disposed=0;
static bool many_rows=false;
static void Execute68kTrap(uint16 trap,M68kRegisters *r) {
 assert(r->a[5]==0x12345678);
 r->d[0]=0;
 if(trap==0xa71e) { r->a[0]=0x1000; return; }
 if(trap==0xa01f) { ++disposed; return; }
 assert(trap==0xa005);
 uint32 pb=r->a[0], p=ReadMacInt32(pb+csParam);
 assert(int16(ReadMacInt16(pb+ioRefNum))==-51);
 switch(ReadMacInt16(pb+csCode)) {
 case cscGetCurMode:
  if(fault==10) WriteMacInt32(0x100,0x300);
  if(fault==11) WriteMacInt32(LMEM_MAIN_DEVICE,0x400);
  if(fault==12) WriteMacInt16(0x200,uint16(-52));
  WriteMacInt32(p+csData,6);WriteMacInt16(p+csMode,130);break;
 case cscGetNextResolution: {
  uint32 prev=ReadMacInt32(p+csPreviousDisplayModeID);
  uint32 next=prev==kDisplayModeIDFindFirstResolution?6:prev==6?23:kDisplayModeIDNoMoreResolutions;
  if(many_rows && prev==23) next=100;
  if(many_rows && prev>=100 && prev<164) next=prev+1;
  if(fault==1 && prev==6) next=6; // cycle before the approved row
  if(fault==2 && prev==6) next=kDisplayModeIDNoMoreResolutions;
  if(fault==3) WriteMacInt32(p+csPreviousDisplayModeID,0);
  if(fault==4 && prev==23) {r->d[0]=uint32(-50);break;} // malformed suffix
  WriteMacInt32(p+csRIDisplayModeID,next);
  WriteMacInt32(p+csHorizontalPixels,next==6?640:832);
  WriteMacInt32(p+csVerticalLines,next==6?480:624);
  WriteMacInt32(p+csRefreshRate,60u<<16);
  WriteMacInt16(p+csMaxDepthMode,fault==5?129:130);break;
 }
 case cscGetModeTiming:
  WriteMacInt32(p+csTimingFormat,0x6465636c);WriteMacInt32(p+csTimingData,1);
  WriteMacInt32(p+csTimingFlags,fault==6?17:1);
  if(fault==7) WriteMacInt32(0x100,0x300); // Handle moved during nested Status
  if(fault==8) r->d[0]=uint32(-50);
  break;
 case cscGetVideoParameters: {
  uint32 vp=ReadMacInt32(p+csVPBlockPtr);
  unsigned w=ReadMacInt32(p+csDisplayModeID)==6?640:832,h=w==640?480:624;
  Mac_memset(vp,0,42);WriteMacInt16(vp+vpRowBytes,w*4);
  WriteMacInt16(vp+vpBounds+4,h);WriteMacInt16(vp+vpBounds+6,fault==9?w-1:w);
  WriteMacInt16(vp+vpPixelSize,32);WriteMacInt16(vp+vpPixelType,16);
  WriteMacInt16(vp+vpCmpCount,3);WriteMacInt16(vp+vpCmpSize,8);break;
 }
 default: assert(false);
 }
}
int main() {
 for(fault=0;fault<=9;++fault) {
  memset(memory,0,sizeof(memory));WriteMacInt32(LMEM_MAIN_DEVICE,0x100);
  WriteMacInt32(0x100,0x200);WriteMacInt16(0x200,uint16(-51));
  NSNativeDisplayMode m={};
  { NativeDisplayStatus status(0x12345678);
    bool ok=status.approved_mode(23,130,m);
    assert(ok==(fault==0 || fault==4));
    if(ok) {assert(m.id==23 && m.width==832 && m.height==624);assert(status.status_calls()==6);}
  }
  assert(disposed==fault+1);
 }
 for(fault=10;fault<=12;++fault) {
  memset(memory,0,sizeof(memory));WriteMacInt32(LMEM_MAIN_DEVICE,0x100);
  WriteMacInt32(0x100,0x200);WriteMacInt16(0x200,uint16(-51));
  NativeDisplayStatus status(0x12345678);
  assert(!status.current()); // Changes DURING the final Status must also refuse.
 }
 fault=4;WriteMacInt32(LMEM_MAIN_DEVICE,0x100);WriteMacInt32(0x100,0x200);
 WriteMacInt16(0x200,uint16(-51));
 NativeDisplayStatus status(0x12345678);NSNativeDisplayMode modes[128];unsigned count=0;
 assert(!status.catalogue(modes,count,false)); // prefix success never licenses full enumeration
 assert(count==2);
 // Execute the actual Console planner, not an imitation of the shortcut.
 fault=0;many_rows=true;
 NSDisplayResizeState request,out;request.width=640;request.height=480;
 assert(plan_console_resize(request,0x12345678,out)==NS_RESIZE_UNCHANGED);
 assert(out.driver_status_calls==4 && out.mode==6 && out.target_width==640);
 request.width=900;request.height=684;
 assert(plan_console_resize(request,0x12345678,out)==NS_RESIZE_READY);
 assert(out.mode==23 && out.target_width==832 && out.target_height==624);
 assert(out.driver_status_calls==76); // Complete 67-row metadata walk, one detail candidate.
 request.explicit_choices=true;
 assert(plan_console_resize(request,0x12345678,out)==NS_RESIZE_READY);
 assert(out.choice_count==2); // 67 refresh rows collapse to two actual geometries.
 assert(out.choices[0].width==640 && out.choices[0].mode==6 && out.choices[0].bits==32);
 assert(out.choices[1].width==832 && out.choices[1].mode==23 && out.choices[1].bits==32);
 request.width=640;request.height=480;
 assert(plan_console_resize(request,0x12345678,out)==NS_RESIZE_READY);
 assert(out.choice_count==2); // Explicit browse must bypass the exact-no-op shortcut.
 request.width=900;request.height=684;request.explicit_choices=false;
 fault=4;
 assert(plan_console_resize(request,0x12345678,out)==NS_RESIZE_REFUSED);
 assert(out.error==-2); // A malformed suffix cannot be licensed by the lazy candidate.
 fault=10;WriteMacInt32(0x100,0x200);
 assert(plan_console_resize(request,0x12345678,out)==NS_RESIZE_REFUSED);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / 'native_status.cpp'
            binary = Path(directory) / 'native_status'
            fixture.write_text(harness + definitions + io +
                '#include "native_display_modes.h"\n' + actual + plan_stubs + plan + driver)
            compiled = subprocess.run(['c++', '-std=c++11', '-I', str(ROOT / 'SheepShaver/src/include'),
                str(fixture), '-o', str(binary)], capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            subprocess.run([str(binary)], check=True, timeout=HARNESS_TIMEOUT_S)

    def test_idle_checkload_set_and_deferred_end_carry_the_actual_context(self):
        emul = read_source(ROOT / 'SheepShaver/src/emul_op.cpp')
        video = read_source(VIDEO)
        self.assertEqual(emul.count('ns_idle_time_service(r->a[5]);'), 2)
        self.assertIn('VideoServiceDynamicMode(caller_a5);', emul)
        self.assertIn('VideoServiceDynamicModeFromCheckLoad(r->a[5]);', emul)
        call = function(video, 'static int16 call_dm_set_display_mode(')
        self.assertIn('r.a[5] = caller_a5;', call)
        self.assertIn('call_dm_one_long(proc_area, 0x0206, state_ptr, caller_a5)', call)
        self.assertIn('deferred_dm_caller_a5 = caller_a5;', call)
        end = function(video, 'static bool finish_deferred_dm_transaction(')
        self.assertIn('call_dm_one_long(proc_area, 0x0207, display_state, deferred_dm_caller_a5,', end)
        self.assertIn('uint32 current_caller_a5, bool from_checkload', end)
        self.assertLess(end.index('ns_dm_end_irq_active=false;'), end.index('Execute68kTrap(0xa01f'))
        self.assertLess(end.index('ns_dm_end_call_active=false;'), end.index('Execute68kTrap(0xa01f'))
        self.assertLess(end.index('deferred_dm_owner=DMEndOwner();'), end.index('Execute68kTrap(0xa01f'))
        self.assertLess(end.index('deferred_dm_end_kind=DM_END_NONE;'), end.index('Execute68kTrap(0xa01f'))
        self.assertIn('r.a[5] = deferred_dm_caller_a5;', end)
        service = function(video, 'static void service_dynamic_mode(bool from_checkload, uint32 caller_a5)\n{')
        self.assertIn('if (!VideoDynamicModeEnabled())', service)
        self.assertIn('finish_deferred_dm_transaction(caller_a5,from_checkload)', service)
        confirmed = function(video, 'static bool service_confirmed_console_resize(')
        self.assertLess(confirmed.index('display_resize_control.begin(request.sequence,display_resize_now())'), confirmed.index('validated_dm_set_kind='))
        self.assertIn('validated_dm_set_kind=target.native?DM_END_PS:DM_END_DEFAULT;', confirmed)
        # #2829: direct VModes Default Display path carries DM_END_DEFAULT only
        # when NS_DM_DIAGNOSTIC_ID is absent, and clears it immediately after Set.
        diag_branch_end = service.index('uint32_t wh = dynamic_mode_request.load(')
        self.assertNotIn('validated_dm_set_kind', service[:diag_branch_end])
        direct_tail = service[diag_branch_end:]
        self.assertIn('const bool default_catalogue_set = !(diag_id && diag_id[0]);', direct_tail)
        self.assertIn('validated_dm_set_kind = default_catalogue_set ? DM_END_DEFAULT : DM_END_NONE;', direct_tail)
        set_pos = direct_tail.index('call_dm_set_display_mode(target_id, depth_mode,')
        self.assertLess(direct_tail.index('validated_dm_set_kind = default_catalogue_set ? DM_END_DEFAULT : DM_END_NONE;'), set_pos)
        self.assertLess(set_pos, direct_tail.index('validated_dm_set_kind = DM_END_NONE;', set_pos))
        self.assertIn('set_err==noErr && dm_end_kind_supported(validated_dm_set_kind)', call)
        self.assertIn('deferred_dm_owner=dm_end_owner_snapshot(main_device,deferred_dm_end_kind);', call)
        cpu = read_source(ROOT / 'SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp')
        nk = function(cpu, 'bool sheepshaver_cpu::deliver_ext_injection_nk(')
        self.assertLess(nk.index('ExcResolveNkCurrentExtVector(sprg_reg(3)'), nk.index('dm_end_nk_ext_decision('))
        self.assertLess(nk.index('apply_exception_entry(ExcEntryPlan::with_sprg_save(te, gpr(1), lr()));'), nk.index('VideoNativeDMEndIRQDelivered(2,'))
        self.assertIn('ExcInjectExternal(pc(), msr_reg(),', nk)
        self.assertIn('exc_host_irq_consume(host_input, pic_pending);', nk)



if __name__ == '__main__':
    unittest.main()
