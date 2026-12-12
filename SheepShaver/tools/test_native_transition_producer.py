"""SYNTHETIC CPU fixture: compile the actual producer, adapter and MSR setter.

This exercises register commits only; it is never guest/native-authority evidence.
"""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CPU = ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp'
PREFIX = '[NATIVE-TRANSITION] '


def sections(source):
    adapter = source[source.index('static ns_native_transition::Core &ns_native_transition_core();'):
                     source.index('\n#endif\n\nvoid powerpc_cpu::set_msr_architectural')]
    setter = source[source.index('void powerpc_cpu::set_msr_architectural(uint32 value, const char *caller)'):
                    source.index('\nvoid powerpc_cpu::execute_mtmsr')]
    start = source.index('case powerpc_registers::SPR_SDR1: {', source.index('void powerpc_cpu::execute_mtspr'))
    sdr1 = source[start:source.index('\n\t\tif (nk_mmu_trace_enabled())', start)]
    return adapter, setter, sdr1


class NativeTransitionProducerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='synthetic-native-transition-')
        cls.directory = Path(cls.tmp.name)
        adapter, setter, sdr1 = sections(CPU.read_text())
        fixture = r'''
#include "ns_native_transition_observer.h"
#include "ns_wp3_line_witness.h"
#include "exc_core.h"
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>
#include <thread>
#include <new>
#define SHEEPSHAVER 1
using uint32=uint32_t;
struct powerpc_registers {
    enum { SPR_SDR1=25 };
    struct HighBatReadTrap { uint32_t operator[](unsigned) const { abort(); } } high_bat;
    uint32_t msr=0,sdr1=0,sr[16]={},bat[16]={},pc=0x12345678;
};
// The WP3 witness is disabled in this fixture. No pending-source read is allowed.
static bool ExcAsyncPending() { assert(false); return false; }
static bool ns_copy_call_observer_on=false;
static void ns_copy_call_observer_invalidate(const char *) { assert(false); }
static bool PagedMmuEnabled() { return false; }
// This producer fixture exercises register commits with no native device owner.
static bool ns_core99_native_engine_active() { return false; }
// #2847 B-prime: the merged mtsdr1 notify gate also opens for NS_M18_XLATE and the
// handler flushes its TLB; both are inert (unarmed) in this fixture.
[[maybe_unused]] static volatile uint32_t ns_xlate_requested = 0;
[[maybe_unused]] static inline void ns_xlate_flush(const char *) {}
namespace newsheep { namespace nkdr { namespace internal {
static bool guest_dsi_live_route_enabled() { return false; }
static bool guest_isi_live_route_requested() { return false; }
}}}
// These synthetic MSR transitions preserve byte order.
static void ppc_le_edge_note(uint32, uint32, const char *, uint32) { assert(false); }
static void pml_live_notify_msr(uint32_t) { assert(false); }
static int ns_m18_2337_history_on=0;
namespace ns2337 { enum { MsrStore }; }
static void ns_m18_2337_history_note(int,powerpc_registers *,int,uint32_t,int,uint32_t) { assert(false); }
class powerpc_cpu {
public:
    powerpc_registers r;
    int execute_depth=1;
    powerpc_registers &regs() { return r; }
    powerpc_registers *regs_ptr() { return &r; }
    uint32_t pc() { return r.pc; }
    void set_msr_architectural(uint32, const char *caller = __builtin_FUNCTION());
    void set_sdr1(uint32_t);
};
''' + adapter + '\n' + setter + '\nvoid powerpc_cpu::set_sdr1(uint32_t s) { switch(25) { ' + sdr1 + '\nbreak; } } }\n' + r'''
static bool failing_sink(void *p,const char *,size_t) { ++*(unsigned *)p; errno=EIO; return false; }
// Registered before the first setter, so this runs after observer finish and
// any function-static Core destructor. Fresh CPU storage avoids dangling regs.
static void late_commit_after_finalization() {
    powerpc_cpu late;
    errno=E2BIG;
    late.set_msr_architectural(0x10);
    late.set_sdr1(0x01230001);
    assert(late.r.msr==0x10 && late.r.sdr1==0x01230001 && errno==E2BIG);
    fputs("SYNTHETIC late commit completed\n",stdout);
}
int main(int argc,char **argv) {
    assert(argc==2);
    const int mode=atoi(argv[1]);
    if(mode==6) assert(atexit(late_commit_after_finalization)==0);
    powerpc_cpu cpu;
    for(unsigned i=0;i<16;++i) {
        cpu.r.sr[i]=0x11000000+i; cpu.r.bat[i]=0x22000000+i;
    }
    errno=E2BIG;
    if(mode==5) {
        ns_native_transition::Core core;
        unsigned writes=0;
        assert(core.configure("1","synthetic-sink-failure",getpid(),failing_sink,&writes));
        const auto pre=ns_native_transition::capture(cpu.r);
        core.transition(&cpu,"msr-architectural-commit",cpu.r.pc,pre,pre);
        core.transition(&cpu,"msr-architectural-commit",cpu.r.pc,pre,pre);
        core.finish();
        assert(writes==1 && errno==E2BIG);
        return 0;
    }
    if(mode==2) {
        for(unsigned i=0;i<140;++i) cpu.set_msr_architectural(0);
        cpu.set_msr_architectural(0x10);
        cpu.set_msr_architectural(0x30);
        cpu.set_sdr1(0x01230001);
        cpu.set_sdr1(0);
    } else if(mode==3) {
        cpu.set_msr_architectural(0);
        powerpc_cpu other; other.set_msr_architectural(0x10);
    } else if(mode==4) {
        cpu.set_msr_architectural(0);
        std::thread t([&] { cpu.set_msr_architectural(0x30); }); t.join();
    } else {
        cpu.set_msr_architectural(0x30); cpu.set_sdr1(0); cpu.set_sdr1(0x01230001);
        assert(cpu.r.msr==0x30 && cpu.r.sdr1==0x01230001);
    }
    assert(errno==E2BIG);
    // Snapshot must be immutable even when backing registers later change.
    cpu.r.sr[0]=0; cpu.r.bat[0]=0;
}
'''
        cpp = cls.directory / 'synthetic.cpp'
        cpp.write_text(fixture)
        cls.binary = cls.directory / 'synthetic'
        subprocess.run(['c++','-std=c++17','-pthread','-Wall','-Wextra','-Werror',
                        '-I'+str(ROOT/'src/include'),str(cpp),str(ROOT/'src/machine/exc_core.cpp'),'-o',str(cls.binary)],
                       check=True, capture_output=True, text=True, timeout=120)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_fixture(self, mode=1, gate='1', nonce='synthetic-fixture-20261015'):
        env = dict(os.environ)
        for key,value in [('NS_NATIVE_TRANSITION_OBSERVER',gate),('NS_NATIVE_TRANSITION_NONCE',nonce)]:
            if value is None:
                env.pop(key,None)
            else:
                env[key]=value
        r = subprocess.run([str(self.binary),str(mode)],env=env,capture_output=True,text=True,check=True,timeout=10)
        return [json.loads(line[len(PREFIX):]) for line in r.stderr.splitlines() if line.startswith(PREFIX)]

    def test_default_disabled_and_malformed_nonce(self):
        for gate in (None,'','0','true','01','1x',' 1'):
            self.assertEqual(self.run_fixture(gate=gate),[])
        for nonce in (None,'','short','x'*65,'a'*15+'"','a'*15+'\n','a'*15+'é'):
            self.assertEqual(self.run_fixture(nonce=nonce),[])

    def test_exact_full_state_order_identity_and_zero_sdr1(self):
        rows=self.run_fixture()
        self.assertEqual([r['kind'] for r in rows],['coverage','transition','transition','transition','end'])
        self.assertEqual([r['ordinal'] for r in rows],list(range(1,6)))
        self.assertEqual(len({(r['pid'],r['cpu'],r['nonce']) for r in rows}),1)
        self.assertGreater(rows[0]['pid'],0)
        self.assertNotEqual(rows[0]['cpu'],'0000000000000000')
        for row in rows:
            self.assertFalse(row['full_native_authority'])
            self.assertEqual(row['source_lane'],'architectural-helper')
        first=rows[1]
        self.assertEqual(first['site'],'msr-architectural-commit')
        self.assertEqual((first['pre']['msr'],first['post']['msr']),('00000000','00000030'))
        self.assertTrue(first['first_dr_edge'] and first['first_ir_edge'])
        for state in (first['pre'],first['post']):
            self.assertEqual(state['sr'],[f'{0x11000000+i:08x}' for i in range(16)])
            self.assertEqual(state['ibat'],[f'{0x22000000+i:08x}' for i in range(8)])
            self.assertEqual(state['dbat'],[f'{0x22000000+i:08x}' for i in range(8,16)])
            self.assertEqual(state['high_bat_status'],'unavailable-uninitialized-not-read')
        self.assertFalse(rows[2]['first_nonzero_sdr1'])
        self.assertEqual(rows[2]['post']['sdr1'],'00000000')
        self.assertEqual(rows[3]['site'],'mtspr-sdr1')
        self.assertTrue(rows[3]['first_nonzero_sdr1'])
        self.assertEqual(rows[-1]['dropped'],0)
        self.assertIn('instruction-fetch',rows[-1]['missing_coverage'])

    def test_truncation_preserves_three_priority_observations(self):
        rows=self.run_fixture(2)
        transitions=[r for r in rows if r['kind']=='transition']
        self.assertEqual(len(transitions),131)
        self.assertEqual([r['ordinal'] for r in rows],list(range(1,len(rows)+1)))
        self.assertTrue(transitions[-3]['first_dr_edge'])
        self.assertTrue(transitions[-2]['first_ir_edge'])
        self.assertTrue(transitions[-1]['first_nonzero_sdr1'])
        end=rows[-1]
        self.assertEqual((end['observed'],end['emitted'],end['dropped']),(144,131,13))
        self.assertTrue(end['truncated'])
        self.assertTrue(all(len(json.dumps(r))<4096 for r in rows))

    def test_foreign_cpu_and_thread_refuse_observation_only(self):
        for mode in (3,4):
            rows=self.run_fixture(mode)
            self.assertEqual(rows[-1]['reason'],'foreign-cpu-or-thread')
            self.assertTrue(rows[-1]['truncated'])
            self.assertEqual(len(rows),3)

    def test_sink_failure_closes_without_guest_change_or_fallback(self):
        self.assertEqual(self.run_fixture(5),[])

    def test_late_commit_after_exit_finish_preserves_closed_recorder(self):
        # Actual adapter/setters: the atexit callback must finish both commits
        # after the end row, without reopening output or touching dead storage.
        env=dict(os.environ,NS_NATIVE_TRANSITION_OBSERVER='1',
                 NS_NATIVE_TRANSITION_NONCE='synthetic-late-commit-20261015')
        result=subprocess.run([str(self.binary),'6'],env=env,capture_output=True,
                              text=True,check=True,timeout=10)
        self.assertEqual(result.stdout,'SYNTHETIC late commit completed\n')
        rows=[json.loads(line[len(PREFIX):]) for line in result.stderr.splitlines()
              if line.startswith(PREFIX)]
        self.assertEqual([r['kind'] for r in rows],
                         ['coverage','transition','transition','transition','end'])
        self.assertEqual(rows[-1]['reason'],'normal-exit')
        self.assertEqual((rows[-1]['observed'],rows[-1]['emitted']),(3,3))
        self.assertEqual([r['ordinal'] for r in rows],list(range(1,6)))

    def test_compiled_order_and_omitted_commit_controls(self):
        source=(self.directory/'synthetic.cpp').read_text()
        # Mutate only the commit. Keep the intervening LE edge check in
        # both compiled controls so they differ solely in capture ordering.
        write='regs().msr = value;'
        commit='native_transition.committed();'
        self.assertEqual(source.count(write),1)
        start=source.index(write)
        end=source.index(commit,start)
        prefix=source[start:end]
        assignment=prefix+commit
        for name,replacement in (
            ('wrong-order',commit+'\n'+prefix),
            ('omitted-commit',prefix)):
            cpp=self.directory/(name+'.cpp')
            binary=self.directory/name
            cpp.write_text(source.replace(assignment,replacement,1))
            subprocess.run(['c++','-std=c++17','-pthread','-I'+str(ROOT/'src/include'),str(cpp),str(ROOT/'src/machine/exc_core.cpp'),'-o',str(binary)],
                           check=True,capture_output=True,text=True, timeout=120)
            env=dict(os.environ,NS_NATIVE_TRANSITION_OBSERVER='1',NS_NATIVE_TRANSITION_NONCE='synthetic-order-control')
            r=subprocess.run([str(binary),'1'],env=env,capture_output=True,text=True,check=True,timeout=10)
            rows=[json.loads(line[len(PREFIX):]) for line in r.stderr.splitlines() if line.startswith(PREFIX)]
            msr=[row for row in rows if row['kind']=='transition' and row['site']=='msr-architectural-commit']
            # Positive contract must fail on each compiled wiring mutation.
            self.assertFalse(len(msr)==1 and msr[0]['post']['msr']=='00000030')

    def test_named_source_wiring(self):
        source=CPU.read_text()
        adapter,setter,sdr1=sections(source)
        for text,assignment in ((setter,'regs().msr = value;'),(sdr1,'regs().sdr1 = s;')):
            self.assertLess(text.index('NsNativeTransitionCapture native_transition('),text.index(assignment))
            self.assertLess(text.index(assignment),text.index('native_transition.committed();'))
            self.assertEqual(text.count('native_transition.committed();'),1)
        self.assertLess(setter.index('native_transition.committed();'),setter.index('pml_live_notify_msr(value)'))
        self.assertEqual(source.count('NsNativeTransitionCapture native_transition('),2)
        self.assertIn('getpid()',adapter)
        self.assertNotIn('guest_data_mmu_live_capture_cpu_snapshot',adapter)
        header=(ROOT/'src/include/ns_native_transition_observer.h').read_text()
        for forbidden in ('pml_live_', 'BoundaryState::', 'NATMEM_', 'ReadMacInt', 'MachineProfile'):
            self.assertNotIn(forbidden,header)

if __name__=='__main__':
    unittest.main()
