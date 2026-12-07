#!/usr/bin/env python3
"""Extract real production adapter, selected-pointer read and PPC commits.

The fixture replaces routing/backing and legacy receipt dependencies only; it
cannot establish live native coverage, handle lifetime or resource semantics.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp'

class LodrValueJournal(unittest.TestCase):
    def test_extracted_production_custody(self):
        source = SOURCE.read_text()
        adapter = source.split('// BEGIN LODR VALUE PRODUCTION ADAPTER')[1].split('// END LODR VALUE PRODUCTION ADAPTER')[0]
        normal = source.split('#define DEFINE_PPC_DATA_ACCESS(SIZE, TYPE)')[1].split('static inline uint32 ppc_data_read_##SIZE##_reversed')[0]
        normal = normal.replace('\\\n', '\n').replace('##SIZE', '2').replace('SIZE', '2').replace('TYPE', 'uint16_t')
        shadow = 'static inline bool ppc_data_arena_shadow_read(' + source.split('static inline bool ppc_data_arena_shadow_read(')[1].split('static inline bool ppc_data_arena_shadow_write(')[0]
        generic = '#ifdef SHEEPSHAVER\n' + source.split('// Raw decoder/register arguments only.')[1].split('template< class RA, class DP, bool LD >')[0]
        generic = '// Raw decoder/register arguments only.' + generic.split('#ifdef SHEEPSHAVER\n', 1)[1]
        generic = '#ifdef SHEEPSHAVER\n' + generic
        # Extracted tail closes the real execute_loadstore method itself.
        prefix = r'''
#define SHEEPSHAVER 1
#include "ns_lodr_value_journal.h"
#include "ns_observer_snapshot_lock.h"
#include "wp4_context_return.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <unistd.h>
using uint32=uint32_t; using uint64=uint64_t; using uint8=uint8_t;
volatile uint32 ns_m18_vm_shadow_active_flag=1; uint32 ns_m18_vm_shadow_publication_generation=1;
NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry={0x399000,0x39d000,0x100000,0x49d000,1,0,1};
uint8 data[8]={0xfd,0x02,0xfc,0xf0}, tail[8]={0x80,0x01,0xab,0xcd};
int registered=0, reads=0, fallback_reads=0; bool fail=false, mmio=false, flat=false;
int NSExitDumpRegisterNamed(const char *,void(*)(void)) { return ++registered; }
bool ppc_data_mmio_read(uint32,uint32,uint32,uint32,bool,uint64 *v) { if(mmio) *v=7; return mmio; }
uint8 *ppc_data_shadow_address(uint32,uint32,uint32,uint32) { return flat ? nullptr : data; }
uint32 vm_do_read_memory_2(uint16_t *p) { ++reads; if(fail) throw std::runtime_error("read"); auto b=(uint8 *)p; return uint32(b[0])<<8|b[1]; }
uint32 vm_read_memory_2(uint32) { ++fallback_reads; return 9; }
#define PPC_INTERP_MMIO_READ_FALLBACK(PC, EA, EXPR) do { (void)(PC); (void)(EA); return (EXPR); } while (0)
uint32 vm_read_memory_4(uint32, const void **) { assert(false); return 0; }
namespace wp4_ext_trial {
bool active, context_open;
void context_operand(void *, unsigned, uint32, uint32, uint32, uint32, const void *) { assert(false); }
}
NsVmArenaShadowPlanStatus ppc_data_arena_shadow_pointers(uint32 pc,uint32 msr,uint32 ea,uint32 w,uint8 **p,NsVmArenaShadowByteRoute *r) {
 if(!NsVmArenaShadowPlanApplies(ns_m18_vm_shadow_geometry,ns_m18_vm_shadow_active_flag,pc)) return NS_VM_ARENA_SHADOW_NOT_APPLICABLE;
 auto s=NsVmArenaShadowPlanBytes(ns_m18_vm_shadow_geometry,msr,ea,w,r);
 if(s==NS_VM_ARENA_SHADOW_READY) for(uint32 i=0;i<w;++i) p[i]=r[i].owner==NS_VM_ARENA_SHADOW_TAIL ? tail+i : data+i;
 return s;
}
bool ppc_data_arena_shadow_ready_or_fatal(NsVmArenaShadowPlanStatus s,uint32,uint32,uint32,uint32) { assert(s!=NS_VM_ARENA_SHADOW_INVALID); return s==NS_VM_ARENA_SHADOW_READY; }
void ns_shadow_access_interp_served(const NsVmArenaShadowByteRoute *,uint32) {}
void ppc_data_first_interp_shadow_scalar_load_receipt(uint32,uint32,uint32,uint32,bool,uint64,const uint8 *,const NsVmArenaShadowByteRoute *) {}
bool ns_actual_tail_scalar_enabled() { return false; }
struct DummyLock { void writer_lock() {} void unlock() {} } s_actual_tail_scalar_lock;
struct DummyObserver { template<class... T> void observe(T...) {} } s_actual_tail_scalar;
int s_actual_tail_context;
void ns_actual_tail_scalar_client_begin(uint32,uint32,uint32,uint32) {}
void ns_actual_tail_scalar_client_end() {}
void ns_vm_first_interp_shadow_scalar_load_client_begin(uint32,uint32,uint32,uint32) {}
void ns_vm_first_interp_shadow_scalar_load_client_end() {}
bool ns_2043_pio_enabled() { return false; }
void ppc_2043_pio_instruction(void *,uint32,uint32,int) {}
'''
        suffix = r'''
struct CPU { uint32 r[32]={}, address=0x68001000, execute_depth=1; struct R { uint32 msr=0x10; } reg;
 uint32 &gpr(unsigned i) { return r[i]; } uint32 pc() { return address; } R &regs() { return reg; }
 void *regs_ptr() { return &reg; } void increment_pc(int n) { address+=n; }
 template<class OP,class RA,class RB,bool LD,int SZ,bool UP,bool RX> void execute(uint32 opcode,uint32 ea) {
''' + generic + r'''
};
struct HalfSigned { static uint32 apply(uint32 v) { return uint32(int32_t(int16_t(v))); } };
struct RAReg { static void set(CPU *c,uint32 op,uint32 v) { c->r[(op>>16)&31]=v; } };
struct operand_RD { static void set(CPU *c,uint32 op,uint32 v) { c->r[(op>>21)&31]=v; } };
struct operand_RS { static uint32 get(CPU *c,uint32 op) { return c->r[(op>>21)&31]; } };
'''
        # Dependent template references need declarations before extracted method.
        suffix = suffix.replace('struct CPU {', 'struct CPU;\nstruct operand_RD { static void set(CPU *,uint32,uint32); };\nstruct operand_RS { static uint32 get(CPU *,uint32); };\ntemplate<int,bool> struct memory_helper { static uint32 load(uint32 pc,uint32 msr,uint32 ea,const void **receipt) { assert(!receipt); return ppc_data_read_2(pc,msr,ea); } static void store(uint32,uint32,uint32,uint32,const void **) {} };\nstruct CPU {')
        suffix = suffix.replace('struct operand_RD { static void set(CPU *c,uint32 op,uint32 v) { c->r[(op>>21)&31]=v; } };', 'void operand_RD::set(CPU *c,uint32 op,uint32 v) { c->r[(op>>21)&31]=v; }')
        suffix = suffix.replace('struct operand_RS { static uint32 get(CPU *c,uint32 op) { return c->r[(op>>21)&31]; } };', 'uint32 operand_RS::get(CPU *c,uint32 op) { return c->r[(op>>21)&31]; }')
        suffix += r'''
const uint32 op=(43u<<26)|(27u<<21)|(24u<<16)|2;
void load(CPU &c,uint32 ea) { c.execute<HalfSigned,RAReg,RAReg,true,2,true,false>(op,ea); }
void reset() { s_lodr_value_failure=0; s_lodr_value=NsLodrValueJournal(); s_lodr_value.enabled=true; data[0]=0xfd; data[1]=2; ns_m18_vm_shadow_publication_generation=1; }
void view() { ns_lodr_candidate_view(0x6c6f6472,-16385,0x2000,0x10000,4096,data,1,true); }
int main(int argc,char **argv) {
 CPU c; c.r[24]=0xdead; c.r[27]=0xbeef;
 view(); load(c,0x107a8);
 if(argc==1) { assert(!registered && !s_lodr_value.used && !s_lodr_value.candidate); ns_lodr_candidate_view(0,0,0,0,0,nullptr,0,false); ns_lodr_value_report(); return 0; }
 assert(registered==1 && reads==1 && fallback_reads==0 && s_lodr_value.used==1);
 auto &a=s_lodr_value.rows[0]; assert(a.committed && a.rd_after==0xfffffd02 && a.ra_after==0x107a8 && a.context.old_ra==0xdead && a.context.old_rd==0xbeef);
 assert(!a.copied && a.value==0xfd02 && a.bytes[0]==0xfd && a.pointers[0]==(uintptr_t)data);
 data[0]=0xfc; data[1]=0xf0; assert(a.value==0xfd02 && a.bytes[0]==0xfd);
 load(c,0x107aa); assert(s_lodr_value.rows[1].value==0xfcf0 && c.r[27]==0xfffffcf0);
 load(c,0x106ba); assert(s_lodr_value.controls_used==1 && s_lodr_value.controls[0].committed);
 load(c,0x499000); load(c,0x499002); load(c,0x499004); load(c,0x499006);
 assert(s_lodr_value.tails==3 && s_lodr_value.rows[2].copied && s_lodr_value.rows[2].bytes[0]==0x80);
 tail[0]=0; assert(s_lodr_value.rows[2].bytes[0]==0x80);
 load(c,0x498fff); // budget already filled, no overwrite
 load(c,0x399000); c.reg.msr=0; load(c,0x399002); assert(s_lodr_value.bodies==2 && s_lodr_value.controls[2].context.msr==0);
 auto save=s_lodr_value.rows[0];
 for(int i=0;i<40;++i) load(c,0x107a8);
 assert(s_lodr_value.frozen && s_lodr_value.used==32 && s_lodr_value.rows[0].value==save.value);
 reset(); view(); load(c,0x106ba); assert(s_lodr_value.triggered && s_lodr_value.controls_used==1 && s_lodr_value.controls[0].committed); load(c,0x499000); assert(s_lodr_value.used==1 && s_lodr_value.tails==1 && s_lodr_value.rows[0].kind==3);
 reset(); ns_lodr_candidate_view(0x6c6f6472,-16385,0x2000,0x10000,4096,data,3,true); assert(s_lodr_value.frozen && !s_lodr_value.candidate);
 reset(); view(); fail=true; uint32 rd=c.r[27],ra=c.r[24]; try { load(c,0x107a8); assert(false); } catch(...) {} fail=false;
 assert(!s_lodr_value.used && c.r[27]==rd && c.r[24]==ra && !s_lodr_value.context_live);
 reset(); view(); load(c,0x107a8); CPU other; load(other,0x106ba); assert(s_lodr_value.frozen && s_lodr_value.controls_used==0);
 reset(); view(); load(c,0x107a8); ++c.execute_depth; load(c,0x106ba); assert(s_lodr_value.frozen); --c.execute_depth;
 reset(); view(); ppc_data_read_2(c.pc(),0x10,0x107a8); assert(s_lodr_value.frozen && !s_lodr_value.used);
 reset(); view(); load(c,0x107a8); ns_m18_vm_shadow_publication_generation=2; load(c,0x107aa); assert(s_lodr_value.frozen && s_lodr_value.used==1);
 reset(); view(); view(); assert(s_lodr_value.frozen);
 reset(); ns_lodr_candidate_view(0x6c6f6472,-16385,0x2000,0xfffffff0,4096,data,1,true); assert(s_lodr_value.frozen && !s_lodr_value.candidate);
 reset(); ns_lodr_candidate_view(0x6c6f6472,-16385,0x2000,0x10000,4097,data,1,true); assert(s_lodr_value.frozen);
 reset(); ns_lodr_candidate_view(0x6c6f6472,-16385,0x2000,0x10000,4096,data,1,false); assert(s_lodr_value.frozen);
 reset(); c.reg.msr=0x10; view(); load(c,0x107a8); load(c,0x498fff); assert(s_lodr_value.rows[1].routes[0].owner==NS_VM_ARENA_SHADOW_BODY && s_lodr_value.rows[1].routes[1].owner==NS_VM_ARENA_SHADOW_TAIL);
 for(int route=0;route<2;++route) { reset(); view(); mmio=route==0; flat=route==1; load(c,0x107a8); assert(!s_lodr_value.used); } mmio=flat=false;
 reset(); view(); load(c,0x107a8); for(int i=0;i<4;++i) load(c,0x106ba); auto control=s_lodr_value.controls[0].value; load(c,0x1083a); assert(s_lodr_value.frozen && s_lodr_value.controls_used==4 && s_lodr_value.controls[0].value==control);
 reset(); view(); auto ctx=NsLodrValueContext{}; ctx.cpu=1; auto seq=s_lodr_value.begin(ctx); assert(seq); assert(!s_lodr_value.begin(ctx) && s_lodr_value.frozen); s_lodr_value.abandon(seq);
 reset(); view(); load(c,0x107a8);
 ns_m18_vm_shadow_geometry.tail_host_base+=16; load(c,0x107aa); assert(s_lodr_value.frozen); ns_m18_vm_shadow_geometry.tail_host_base-=16;
 reset(); view(); for(unsigned i=1;i<NsLodrValueJournal::Contexts;++i) s_lodr_value.event("fixture"); auto first=s_lodr_value.events[0].name; s_lodr_value.event("overflow"); assert(s_lodr_value.frozen && s_lodr_value.events_used==16 && s_lodr_value.events[0].name==first);
 reset(); view(); load(c,0x107a8);
 if(argc>2 && !strcmp(argv[2],"busy")) { s_lodr_value_lock.writer_lock(); ns_lodr_value_report(); s_lodr_value_lock.unlock(); load(c,0x107aa); assert(s_lodr_value.frozen && s_lodr_value.used==1); }
 else if(argc>2) { FILE *sink=tmpfile(); assert(sink); dup2(fileno(sink),fileno(stderr)); fclose(sink); close(fileno(stderr)); ns_lodr_value_report(); assert(s_lodr_value_failure==2 && s_lodr_value.frozen); }
 else ns_lodr_value_report();
 return 0;
}
'''
        with tempfile.TemporaryDirectory() as temp:
            cpp = Path(temp)/'fixture.cpp'
            cpp.write_text(prefix+adapter+shadow+normal+suffix)
            exe = Path(temp)/'fixture'
            built = subprocess.run(['c++','-std=c++17','-I'+str(ROOT/'SheepShaver/src/include'),str(cpp),'-o',str(exe)],capture_output=True,text=True, timeout=120)
            self.assertEqual(built.returncode,0,built.stderr)
            for flag in [None,'0','yes','01','1']:
                env=dict(os.environ); env.pop('NS_M18_LODR_VALUE_JOURNAL',None)
                if flag is not None: env['NS_M18_LODR_VALUE_JOURNAL']=flag
                run=subprocess.run([str(exe)]+(['on'] if flag=='1' else []),env=env,capture_output=True,text=True, timeout=120)
                self.assertEqual(run.returncode,0,run.stderr)
                if flag!='1': self.assertEqual(run.stderr,'')
                else:
                    self.assertIn('derived-from-returned-scalar-endian-contract',run.stderr)
                    self.assertIn('MISSING-IN-WINDOW-CANDIDATE-CONTROL',run.stderr)
                    self.assertIn('lifetime=UNKNOWN',run.stderr)
                    self.assertIn('rb_field_index=',run.stderr)
                    self.assertIn('old_gpr_at_rb_field=',run.stderr)
            env['NS_M18_LODR_VALUE_JOURNAL']='1'
            busy=subprocess.run([str(exe),'on','busy'],env=env,capture_output=True,text=True, timeout=30)
            self.assertEqual(busy.returncode,0,busy.stderr)
            self.assertIn('REFUSED-SNAPSHOT',busy.stderr)
            output=subprocess.run([str(exe),'on','output-fail'],env=env,capture_output=True,text=True, timeout=30)
            self.assertEqual(output.returncode,0,output.stderr)

if __name__=='__main__': unittest.main()
