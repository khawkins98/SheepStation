"""Compile actual PAGED-READ emitters/triggers; synthetic memory, no guest boot."""
from pathlib import Path
import os
import hashlib
import json
import subprocess
import signal
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CPU = ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp'


def actual_binding(source):
    start = source.index('static bool s_paged_read_ran = false;')
    end = source.index('/* NS_M18_BLUE_CTX', start)
    arm = source.index('static void ns_m18_paged_read_arm(void)\n{')
    arm_end = source.index('\n/* ---- NS_JIT_INVALIDATION_PROFILE', arm)
    return source[start:end] + source[arm:arm_end]


PREAMBLE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
struct powerpc_registers { uint32_t sdr1,msr; };
static void *s_active_cpu=(void *)1;
enum pml_regime_t { PML_IDENTITY,PML_SOFTMMU };
static void *pml_live(){return NULL;}
static int pml_translate(void *,uint32_t va,uint32_t *pa,pml_regime_t *r){
 if(va==0x104)return 0;
 *pa=va;*r=va==0x108?PML_SOFTMMU:PML_IDENTITY;return 1;
}
static uint32_t vm_read_memory_4(uint32_t va){return va==0x100?0x12345678:0;}
static uint32_t pml_live_get_sdr1(){return 0x1234;}
static uint32_t pml_live_get_msr(){return 0x30;}
extern "C" { uint64_t ns_m18_natmem_emu_base; }
static uint32_t emu[0x3000/4];
'''
DRIVER = r'''
int main(int argc,char **argv){
 if(argc!=2)return 2;
 struct rlimit limit={0,0};setrlimit(RLIMIT_CORE,&limit);
 emu[0x100/4]=__builtin_bswap32(0xabcdef01u);
 ns_m18_natmem_emu_base=(uint64_t)(uintptr_t)emu;
 if(strcmp(argv[1],"disabled"))setenv("NS_M18_PAGED_READ","100:3",1);
 else unsetenv("NS_M18_PAGED_READ");
 ns_m18_paged_read_arm();powerpc_registers r={0x1234,0x30};
 if(!strcmp(argv[1],"trap-final") || !strcmp(argv[1],"trap-exit") || !strcmp(argv[1],"abort")){
  ns_m18_paged_read_dump(&r);ns_m18_paged_read_dump(&r);
 }
 if(!strcmp(argv[1],"abort")){fflush(stderr);abort();}
 if(!strcmp(argv[1],"trap-final") || !strcmp(argv[1],"final") || !strcmp(argv[1],"disabled"))
  ns_m18_paged_read_cpu_teardown();
 if(!strcmp(argv[1],"missing"))s_active_cpu=NULL;
 return 0;
}
'''


class PagedReadPhaseTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        source = actual_binding(CPU.read_text())
        cls.binary = Path(cls.tmp.name) / 'paged-read'
        cpp = Path(cls.tmp.name) / 'fixture.cpp'
        fixture = PREAMBLE + source + DRIVER
        cls.fixture_sha256 = hashlib.sha256(fixture.encode()).hexdigest()
        cpp.write_text(fixture)
        built = subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', str(cpp),
                                '-o', str(cls.binary)], capture_output=True, text=True, timeout=120)
        if built.returncode:
            raise AssertionError(built.stderr)

    def run_case(self, mode):
        result = subprocess.run([str(self.binary), mode], capture_output=True, text=True, timeout=5)
        if os.environ.get('NS_PAGED_READ_TEST_RECEIPTS'):
            directory = Path(os.environ['NS_PAGED_READ_TEST_RECEIPTS'])
            directory.mkdir(parents=True, exist_ok=True)
            (directory / (mode + '.json')).write_text(json.dumps({
                'fixture_sha256': self.fixture_sha256, 'mode': mode,
                'exit': result.returncode, 'stdout': result.stdout, 'stderr': result.stderr,
            }, indent=2) + '\n')
        return result

    def assert_rows(self, text, phases):
        self.assertNotIn("INVALID", text)
        lines = text.splitlines()
        arm = lines[0]
        self.assertIn('optional-twi-trap+conditional-cpu-teardown-or-atexit', arm)
        self.assertIn('final-not-guaranteed=abort/_Exit/missing-CPU', arm)
        self.assertNotIn('never silent', arm)
        headers = [l for l in lines if ' SDR1=' in l]
        self.assertEqual(len(headers), len(phases))
        rows = [l for l in lines if l.startswith('  [0x')]
        self.assertEqual(len(rows), 5 * len(phases))
        for seq, phase in enumerate(phases, 1):
            suffix = f'phase=@{phase} dump_seq={seq}'
            block = rows[(seq-1)*5:seq*5]
            self.assertTrue(all(l.endswith(suffix) for l in block), block)
            self.assertIn('val=0x12345678', block[0])
            self.assertIn('EMU-PAGE val=0xabcdef01', block[1])
            self.assertIn('TRANSLATE-FAIL', block[2])
            self.assertNotIn('val=', block[2])
            self.assertIn('MEASURED(SOFTMMU)', block[3])
            self.assertIn('val=0x00000000', block[3])
            self.assertTrue(headers[seq-1].endswith(suffix))
            self.assertIn(f'len=3 {suffix}', text)

    def test_actual_early_and_final_output(self):
        for mode, phases in [('trap-final',['twi-trap','cpu-teardown']),
                             ('trap-exit',['twi-trap','atexit']),
                             ('final',['cpu-teardown'])]:
            with self.subTest(mode=mode):
                r = self.run_case(mode)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assert_rows(r.stderr, phases)

    def test_missing_owner_and_disabled(self):
        r = self.run_case('missing')
        self.assertEqual(r.returncode, 0)
        self.assertIn('INVALID', r.stderr)
        self.assertIn('phase=@atexit dump_seq=1', r.stderr)
        self.assertNotIn('val=', r.stderr)
        r = self.run_case('disabled')
        self.assertEqual(r.returncode, 0)
        self.assertEqual(r.stderr, '')

    def test_abort_leaves_only_the_early_receipt(self):
        r = self.run_case('abort')
        self.assertEqual(r.returncode, -signal.SIGABRT)
        self.assert_rows(r.stderr, ['twi-trap'])
        self.assertNotIn('phase=@atexit', r.stderr)
        self.assertNotIn('phase=@cpu-teardown', r.stderr)

    def test_production_trigger_bindings(self):
        cpu = CPU.read_text()
        destructor = cpu[cpu.index('powerpc_cpu::~powerpc_cpu()'):cpu.index('powerpc_cpu::~powerpc_cpu()')+1500]
        self.assertIn('ns_m18_paged_read_cpu_teardown();', destructor)
        execute = (CPU.parent / 'ppc-execute.cpp').read_text()
        self.assertIn('ns_m18_paged_read_dump(&regs());', execute)
        self.assertIn('ns_m18_paged_read_arm();', cpu)


if __name__ == '__main__':
    unittest.main()
