#!/usr/bin/env python3
"""Compile the production scalar read endpoint plus the actual observer adapter.

Only the pointer resolver/old receipts/exit registry are replaced. This checks
the served-buffer seam, not Mach allocation, live dispatcher or JIT coverage.
"""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp'


class ActualTailScalar(unittest.TestCase):
    def test_production_endpoint(self):
        metadata = json.loads((ROOT/'SheepShaver/tools/diagnostics/actual-tail-scalar-lanes.json').read_text())
        self.assertEqual(metadata['capacity'], 256)
        self.assertIn('native JIT', metadata['excluded'])
        source = SOURCE.read_text()
        vector = source.split('void powerpc_cpu::execute_vector_load(uint32 opcode)')[1].split('void powerpc_cpu::execute_vector_store')[0]
        for width in [1, 2, 4]:
            self.assertIn(f'ppc_data_read_{width}(pc(), regs().msr, ea)', vector)
        self.assertIn('ppc_data_arena_shadow_read_bytes(', vector)
        self.assertNotIn('ns_actual_tail_scalar_client_begin(', vector)
        adapter = source.split('static NsActualTailScalarObserver s_actual_tail_scalar;')[1]
        adapter = 'static NsActualTailScalarObserver s_actual_tail_scalar;' + adapter.split(
            'static inline bool ppc_data_arena_shadow_ready_or_fatal(')[0]
        endpoint = source.split('static inline bool ppc_data_arena_shadow_read(')[1]
        endpoint = 'static inline bool ppc_data_arena_shadow_read(' + endpoint.split(
            'static inline bool ppc_data_arena_shadow_write(')[0]
        self.assertIn('ns_actual_tail_scalar_client_begin(pc(), opcode, gpr(24), gpr(27));', source)
        code = r'''
#include "ns_actual_tail_scalar.h"
#include "ns_observer_snapshot_lock.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <initializer_list>
using uint32 = uint32_t; using uint64 = uint64_t; using uint8 = uint8_t;
volatile uint32_t ns_m18_vm_shadow_active_flag = 1;
uint32_t ns_m18_vm_shadow_publication_generation = 1;
NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry = {0x399000,0x39d000,0x100000,0x49d000,1,0,1};
uint8_t body[8]={0x12,0x34,0x56,0x78}, tail[8]={0xab,0xcd,0xef,0x91}, emu[8]={0x61,0x72,0x83,0x94};
bool redirect = false;
int registered = 0;
int NSExitDumpRegisterNamed(const char *, void (*)(void)) { return ++registered; }
NsVmArenaShadowPlanStatus ppc_data_arena_shadow_pointers(uint32 pc,uint32 msr,uint32 ea,uint32 w,uint8 **p,NsVmArenaShadowByteRoute *r) {
 if (!NsVmArenaShadowPlanApplies(ns_m18_vm_shadow_geometry, ns_m18_vm_shadow_active_flag,pc)) return NS_VM_ARENA_SHADOW_NOT_APPLICABLE;
 auto status=NsVmArenaShadowPlanBytes(ns_m18_vm_shadow_geometry,msr,ea,w,r);
 if(status!=NS_VM_ARENA_SHADOW_READY) return status;
 for(uint32 i=0;i<w;++i) p[i]=r[i].owner==NS_VM_ARENA_SHADOW_TAIL ? (redirect ? emu+i : tail+i) : r[i].owner==NS_VM_ARENA_SHADOW_BODY ? body+i : emu+i;
 return status;
}
bool ppc_data_arena_shadow_ready_or_fatal(NsVmArenaShadowPlanStatus s,uint32,uint32,uint32,uint32) { assert(s!=NS_VM_ARENA_SHADOW_INVALID); return s==NS_VM_ARENA_SHADOW_READY; }
void ns_lodr_value_return(uint32,uint32,uint32,uint32,bool,uint64,const uint8 *,uint8 *const *,const NsVmArenaShadowByteRoute *) {}
void ns_shadow_access_interp_served(const NsVmArenaShadowByteRoute *,uint32) {}
void ppc_data_first_interp_shadow_scalar_load_receipt(uint32,uint32,uint32,uint32,bool,uint64,const uint8 *,const NsVmArenaShadowByteRoute *) {}
''' + adapter + endpoint + r'''
int main(int argc,char **argv) {
 bool on=argc>1;
 const uint32 pc=0x6806da60;
 ns_actual_tail_scalar_client_begin(pc,0xa0980000,0x4991e2,0x4ed0);
 if(argc>2 && !strcmp(argv[2],"busy")) { s_actual_tail_scalar_lock.writer_lock(); ns_actual_tail_scalar_report(); s_actual_tail_scalar_lock.unlock(); return 0; }
 if(argc>2 && !strcmp(argv[2],"empty")) { ns_actual_tail_scalar_report(); return 0; }
 uint64 value=0;
 assert(ppc_data_arena_shadow_read(pc,0x10,0x399000,4,false,&value) && value==0x12345678);
 assert(ppc_data_arena_shadow_read(pc,0,0x399000,4,false,&value) && value==0x61728394);
 assert(ppc_data_arena_shadow_read(pc,0x10,0x499000,4,false,&value) && value==0xabcdef91);
 assert(ppc_data_arena_shadow_read(pc,0,0x499000,4,true,&value) && value==0x91efcdab);
 assert(ppc_data_arena_shadow_read(pc,0x10,0x498fff,2,false,&value) && value==0x12cd);
 if(!on) {
  assert(!registered && !s_actual_tail_scalar.used && !s_actual_tail_scalar.served[0] && !s_actual_tail_scalar.served[1]);
  s_actual_tail_context.valid=true; ns_actual_tail_scalar_client_end(); assert(s_actual_tail_context.valid);
  ns_actual_tail_scalar_report(); return 0;
 }
 assert(registered==1 && s_actual_tail_scalar.used==3 && s_actual_tail_scalar.controls_used==2);
 assert(s_actual_tail_scalar.rows[0].context.r24==0x4991e2 && s_actual_tail_scalar.rows[0].context.r27==0x4ed0);
 assert(s_actual_tail_scalar.rows[2].route[0].owner==NS_VM_ARENA_SHADOW_BODY && s_actual_tail_scalar.rows[2].route[1].owner==NS_VM_ARENA_SHADOW_TAIL);
 // A changed resolver-selected owner pointer must change actual returned bytes,
 // and the saved row must survive subsequent backing mutation without reread.
 redirect=true;
 assert(ppc_data_arena_shadow_read(pc,0x10,0x499000,4,false,&value) && value==0x61728394);
 assert(s_actual_tail_scalar.rows[3].host[0]==(uintptr_t)emu && s_actual_tail_scalar.rows[3].bytes[0]==0x61);
 emu[0]=0xff; assert(s_actual_tail_scalar.rows[3].bytes[0]==0x61);
 if(argc>2 && !strcmp(argv[2],"overflow")) {
  for(int i=0;i<300;++i) assert(ppc_data_arena_shadow_read(pc,0x10,0x499000,1,false,&value));
  assert(s_actual_tail_scalar.overwritten==48); ns_actual_tail_scalar_report(); return 0;
 }
 ns_actual_tail_scalar_client_end();
 // Vector element fallback widths1/2/4 use these scalar accessors without
 // execute_loadstore's generic context (source bindings asserted above).
 for(uint32 w : {1u,2u,4u}) assert(ppc_data_arena_shadow_read(pc,0x10,0x499000,w,false,&value));
 assert(!s_actual_tail_scalar.rows[4].context.valid && s_actual_tail_scalar.missing_context==3);
 auto before=s_actual_tail_scalar.used;
 assert(!ppc_data_arena_shadow_read(0x50310000,0x10,0x499000,1,false,&value));
 ns_m18_vm_shadow_active_flag=0;
 assert(!ppc_data_arena_shadow_read(pc,0x10,0x499000,1,false,&value));
 ns_m18_vm_shadow_active_flag=1; ns_m18_vm_shadow_geometry.mode=0;
 assert(!ppc_data_arena_shadow_read(pc,0x10,0x499000,1,false,&value));
 assert(s_actual_tail_scalar.used==before);
 ns_m18_vm_shadow_geometry.mode=1;
 ns_actual_tail_scalar_client_begin(pc,0xa0980001,0x4991e2,0x4ed0); // no handler-semantic promotion
 for(int i=0;i<300;++i) assert(ppc_data_arena_shadow_read(pc,0x10,0x499000,1,false,&value));
 assert(s_actual_tail_scalar.used==256 && s_actual_tail_scalar.overwritten==51);
 ++ns_m18_vm_shadow_publication_generation;
 assert(ppc_data_arena_shadow_read(pc,0x10,0x499000,1,false,&value));
 assert(s_actual_tail_scalar.changed && s_actual_tail_scalar.refused==1);
 s_actual_tail_scalar.observe(1,1,ns_m18_vm_shadow_geometry,pc,0,0xffffffff,8,false,0,nullptr,nullptr,nullptr,{});
 assert(s_actual_tail_scalar.refused==2);
 ns_actual_tail_scalar_report(); ns_actual_tail_scalar_report();
}
'''
        with tempfile.TemporaryDirectory() as temp:
            cpp, binary = Path(temp)/'test.cpp', Path(temp)/'test'
            cpp.write_text(code)
            subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                            '-I', str(ROOT/'SheepShaver/src/include'), str(cpp),
                            '-o', str(binary)], check=True, timeout=120)
            env = dict(os.environ)
            env.pop('NS_M18_ACTUAL_TAIL_SCALAR', None)
            off = subprocess.run([str(binary)], env=env, capture_output=True, text=True, check=True, timeout=30)
            self.assertEqual(off.stderr, '')
            for invalid in ['0', '01', 'true']:
                env['NS_M18_ACTUAL_TAIL_SCALAR'] = invalid
                off = subprocess.run([str(binary)], env=env, capture_output=True, text=True, check=True, timeout=30)
                self.assertEqual(off.stderr, '')
            env['NS_M18_ACTUAL_TAIL_SCALAR'] = '1'
            on = subprocess.run([str(binary), 'on'], env=env, capture_output=True, text=True, check=True, timeout=30)
            self.assertEqual(on.stderr.count('[ACTUAL-TAIL-SCALAR-SUMMARY]'), 1)
            self.assertEqual(on.stderr.count('[ACTUAL-TAIL-SCALAR]'), 258)
            self.assertIn('overwritten=51 refused=2', on.stderr)
            self.assertIn('coverage=REFUSED-INCOMPLETE', on.stderr)
            empty = subprocess.run([str(binary), 'on', 'empty'], env=env, capture_output=True, text=True, check=True, timeout=30)
            self.assertIn('coverage=NON-MEASUREMENT', empty.stderr)
            self.assertNotIn('[ACTUAL-TAIL-SCALAR]', empty.stderr)
            overflow = subprocess.run([str(binary), 'on', 'overflow'], env=env, capture_output=True, text=True, check=True, timeout=30)
            self.assertIn('coverage=CENSORED-LAST-256', overflow.stderr)
            self.assertIn('overwritten=48 refused=0', overflow.stderr)
            busy = subprocess.run([str(binary), 'on', 'busy'], env=env, capture_output=True, text=True, check=True, timeout=30)
            self.assertIn('reason=live-writer-snapshot-busy counts=UNPRINTED rows=UNPRINTED', busy.stderr)
            self.assertNotIn('[ACTUAL-TAIL-SCALAR]', busy.stderr)


if __name__ == '__main__':
    unittest.main()
