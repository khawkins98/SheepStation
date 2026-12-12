"""Actual selection observer controls; synthetic handler returns are not guest execution."""
from pathlib import Path
import os
import json
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]

class SelectionAuthTest(unittest.TestCase):
    def run_binding(self, mutation=None, seam_mutation=None, resolver_mutation=None):
        source = (ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp').read_text()
        body = source[source.index('/* #1419 UI AUTH BEGIN'):source.index('/* #1419 UI AUTH END */')]
        header = (ROOT / 'src/kpx_cpu/src/cpu/ppc/selection_auth.h').read_text()
        if mutation:
            old, new = mutation
            self.assertEqual(header.count(old), 1)
            header = header.replace(old, new)
        fixture = (ROOT / 'tools/ui-auth-test.cpp').read_text()
        fixture = fixture.replace('struct powerpc_registers { uint64_t gpr[32]; };', 'struct TestCR { uint32_t get() const { return 0; } };\nstruct powerpc_registers { uint64_t gpr[32]; TestCR cr; uint32_t lr,msr; };\n#include "vm_caller_continuation.h"\nstatic NsContinuation s_vm_cont;\nstatic int s_vm_cont_state=1;\nstatic unsigned char selection_rom[256],selection_emu[256],source_earlier_emu[48],source_earlier_rom[48],source_target_emu[16],source_target_rom[16];')
        fixture = fixture.replace('if(!src)return 1;', '''if(host>=ns_m18_natmem_emu_base+0x50004960 && host+n<=ns_m18_natmem_emu_base+0x50004a60)src=selection_emu+(host-ns_m18_natmem_emu_base-0x50004960);
    if(host>=(uintptr_t)ROMBaseHost+0x4960 && host+n<=(uintptr_t)ROMBaseHost+0x4a60)src=selection_rom+(host-(uintptr_t)ROMBaseHost-0x4960);
    if(host>=ns_m18_natmem_emu_base+0x50066650 && host+n<=ns_m18_natmem_emu_base+0x50066680)src=source_earlier_emu+(host-ns_m18_natmem_emu_base-0x50066650);
    if(host>=(uintptr_t)ROMBaseHost+0x66650 && host+n<=(uintptr_t)ROMBaseHost+0x66680)src=source_earlier_rom+(host-(uintptr_t)ROMBaseHost-0x66650);
    if(host>=ns_m18_natmem_emu_base+0x502fcf00 && host+n<=ns_m18_natmem_emu_base+0x502fcf10)src=source_target_emu+(host-ns_m18_natmem_emu_base-0x502fcf00);
    if(host>=(uintptr_t)ROMBaseHost+0x2fcf00 && host+n<=(uintptr_t)ROMBaseHost+0x2fcf10)src=source_target_rom+(host-(uintptr_t)ROMBaseHost-0x2fcf00);
    if(!src)return 1;''')
        fixture = fixture.replace('/* ACTUAL_BINDING */', body+'\n#include "selection_auth.h"')
        start = source.index('const uint64_t selection_token=s_selection_state==1')
        end = source.index('\n', source.index('if(selection_token)ns_selection_after',start))
        seam = source[start:end]
        # Keep the whole dispatch conditional between the real hooks. This
        # fixture exercises the BE arm. The LE fallback is inside SHEEPSHAVER.
        before, *dispatch, after = seam.splitlines()
        execute = '\n'.join(dispatch)
        self.assertEqual(dispatch[-1].strip(), 'ii->execute(this, opcode);')
        self.assertEqual(execute.count('ii->execute(this, opcode);'), 2)
        if seam_mutation == 'omit_before': before = 'const uint64_t selection_token=0;'
        if seam_mutation == 'omit_after': after = '(void)selection_token;'
        if seam_mutation == 'after_before_execute': seam = '\n'.join([before,after,execute])
        else: seam = '\n'.join([before,execute,after])
        driver = r"""
static bool selection_throw;
class SelectionDriver;
struct SelectionHandler { void execute(SelectionDriver *, uint32_t); };
class SelectionDriver {
public:
    powerpc_registers r={}; uint32_t next_pc=0x68001000;
    powerpc_registers *regs_ptr(){return &r;}
    uint32_t pc(){return next_pc;}
    void run(){
        const uint32_t opcode=0xb01d0af0; unsigned execute_depth=1;
        SelectionHandler handler; SelectionHandler *ii=&handler;
        (void)execute_depth;
        /* ACTUAL_EXECUTION_SEAM */
    }
};
void SelectionHandler::execute(SelectionDriver *cpu,uint32_t){if(selection_throw)throw 7;ram[0xaf1]=10;cpu->next_pc+=4;}
static void selection_seam_controls(){
    selection_reset();SelectionDriver cpu;cpu.r.gpr[24]=0x50004a0e;cpu.r.gpr[1]=0x2000;
    cpu.run();assert(s_selection.n==1 && s_selection.events[0].n==1);
    const NsSelectionPair &p=s_selection.events[0].pairs[0];
    assert(p.state==1 && p.before.af0.value==0 && p.after.af0.value==10);
    assert(p.before.regs.pc==0x68001000 && p.after.regs.pc==0x68001004);
    assert(p.before.regs.opcode==0xb01d0af0 && s_selection.events[0].has_change);
    selection_reset();selection_throw=true;
    try{cpu.run();assert(false);}catch(int){}
    selection_throw=false;assert(s_selection.events[0].pairs[0].state==0 && !s_selection.events[0].has_change);
    cpu.run();assert(s_selection.events[0].pairs[0].state==2 && s_selection.events[0].invalid_pairs==1);
}
""".replace('/* ACTUAL_EXECUTION_SEAM */',seam)
        fragment = (ROOT / 'tools/selection-auth-test.cpp').read_text()
        access = (ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text()
        begin = access.index('static inline uint8 *ppc_data_shadow_address')
        resolver = access[begin:access.index('\nstatic inline NsVmArenaShadowPlanStatus',begin)]
        if resolver_mutation:
            old,new=resolver_mutation
            self.assertEqual(resolver.count(old),1)
            resolver=resolver.replace(old,new)
        begin = access.index('static inline uint32 ppc_data_read_1(')
        scalar = access[begin:access.index('\nstatic inline uint64 ppc_data_read_8(',begin)]
        route_fixture = (ROOT / 'tools/source-route-test.cpp').read_text().replace('/* ACTUAL_SOURCE_ACCESSORS */',resolver+'\n'+scalar)
        fixture = fixture.replace('int main()', fragment+driver+route_fixture+'\nint main()')
        fixture = fixture.replace('printf("ui-auth: PASS', 'selection_controls(); selection_seam_controls(); source_controls(); printf("ui-auth: PASS')
        self.assertIn('selection_controls();', fixture)
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp)
            (p/'selection_auth.h').write_text(header)
            (p/'test.cpp').write_text(fixture)
            cmd = [os.environ.get('NS_UI_TEST_CXX','c++'),'-std=c++11','-pthread','-Wall','-Wextra','-Werror','-I',str(p),'-I',str(ROOT/'src/kpx_cpu/src/cpu/ppc'),'-I',str(ROOT/'src/include'),str(p/'test.cpp'),'-o',str(p/'test')]
            built = subprocess.run(cmd,capture_output=True,text=True, timeout=120)
            self.assertEqual(built.returncode,0,built.stderr)
            result = subprocess.run([str(p/'test')],capture_output=True,text=True,timeout=10)
            receipts = os.environ.get('NS_SELECTION_TEST_RECEIPTS')
            if receipts:
                directory=Path(receipts);directory.mkdir(parents=True,exist_ok=True)
                key=json.dumps({'seam':seam_mutation,'resolver':resolver_mutation,'header':mutation},sort_keys=True)
                import hashlib
                name=hashlib.sha256(key.encode()).hexdigest()[:12]
                (directory/(name+'.json')).write_text(json.dumps({'control':key,'source_sha256':hashlib.sha256(fixture.encode()).hexdigest(),'compiler':cmd[0],'compile_exit':built.returncode,'runtime_exit':result.returncode,'stderr':result.stderr,'stdout':result.stdout},indent=2)+'\n')
            if mutation or seam_mutation or resolver_mutation:
                self.assertNotEqual(result.returncode,0,result.stdout)
                self.assertIn('Assertion',result.stderr)
            else:
                self.assertEqual(result.returncode,0,result.stderr)
                self.assertIn('selection-auth: PASS',result.stdout)
                print(result.stdout.strip())
    def test_actual_binding(self): self.run_binding()
    def test_actual_seam_mutations(self):
        for mutation in ['omit_before', 'omit_after', 'after_before_execute']:
            with self.subTest(mutation=mutation): self.run_binding(seam_mutation=mutation)
    def test_source_route_mutations(self):
        branch='return ns_source_route_selected((uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea),instruction_pc,msr,ea,width,NS_SOURCE_ARENA_EMU);'
        for replacement in [
            'return (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea);',
            branch.replace('NS_SOURCE_ARENA_EMU','NS_SOURCE_LOWMEM'),
            branch.replace('ns_m18_natmem_emu_base + ea','ns_m18_natmem_emu_base + ea + 4'),
        ]:
            self.run_binding(resolver_mutation=(branch,replacement))
        for change in [
            ('e.answer_state!=NS_CONT_BRIDGE || !e.returned_witness','false || !e.returned_witness'),
            ('!memcmp(e.target_emu.bytes,ns_source_target_pin,16)','true'),
            ('else if(e.selection_seen)++e.tail;','else ++e.tail;'),
            ('if(!p.access_n)return 2;','if(!p.access_n)return 1;'),
        ]:
            self.run_binding(mutation=change)
    def test_claim_mutations(self):
        for change in [
            ('!memcmp(e.code_emu.bytes,ns_selection_pin,256)', 'true'),
            ('p.token!=token || p.before.regs.depth!=depth || p.state!=0 || p.owner!=(uint64_t)(uintptr_t)r || p.route!=route', 'false'),
            ('ns_selection_report(&s_selection_snapshot.value);','ns_selection_report(&s_selection);'),
            ('e.first_change=e.n-1;', 'e.first_change=0;'),
            (' || p.owner!=(uint64_t)(uintptr_t)r', ''),
            (' || p.route!=route', ''),
            ('if(!ns_ui_auth_wait_now(&now)){++s_selection.clock_failures;', 'if(false && !ns_ui_auth_wait_now(&now)){++s_selection.clock_failures;'),
            ('else ++s_selection.ring_overwrites;', 'else {}'),
        ]:
            with self.subTest(change=change): self.run_binding(change)
if __name__=='__main__': unittest.main()
