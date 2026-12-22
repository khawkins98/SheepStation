"""Actual range predicates/printf statements with synthetic registers and backing words.

No guest execution, dispatch authentication, frame authentication or A-line coverage is
simulated. Extraction preserves the production selection/formatting under test (#1253).
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

CPU = Path(__file__).resolve().parents[1] / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp'


def extract(source):
    def region(start, end):
        assert source.count(start) == 1, start
        a = source.index(start)
        return source[a:source.index(end, a)]
    first = region('\tconst uint32_t exc_first =', '\t\t/* A selector-created VM mapping')
    # The remaining SYSERR body handles unrelated optional captures. Close that
    # original conditional here; do not substitute a fixture predicate/emitter.
    low = region('\tif (hits >= 8) return;', '\tif (cur == 0u && p == 0x10066722u)')
    return first + '\n}\n' + low


PREAMBLE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
struct powerpc_registers {uint32_t gpr[32],lr,ctr;};
static uint32_t words[1024];
static void *ns_m18_guest_host_addr(uint32_t a){return words+(a/4)%1024;}
static uint32_t ns_m18_bootstate_read32(uint32_t a){return __builtin_bswap32(words[(a/4)%1024]);}
static void observe(uint32_t p,uint32_t cur,uint32_t ppc_pc,bool v0213,int budget){
 powerpc_registers state={},*r=&state;
 for(unsigned i=0;i<32;i++)r->gpr[i]=0x100+i*4;
 r->lr=0x12345678;r->ctr=0x89abcdef;
 const uint32_t pp=0x00f10798,pd0=0x2345,pd2=0x6789,pa7=0x100;
 int hits=budget,syserr_hits=budget,cte_hits=budget;
'''
DRIVER = r'''
}
int main(int argc,char **argv){
 if(argc!=6)return 2;
 for(unsigned i=0;i<1024;i++)words[i]=__builtin_bswap32(0x11220000+i);
 observe(strtoul(argv[1],NULL,16),strtoul(argv[2],NULL,16),
         strtoul(argv[3],NULL,16),atoi(argv[4]),atoi(argv[5]));
 return 0;
}
'''


class ExcRangeReceiptTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.source = CPU.read_text()
        cls.part = extract(cls.source)
        cls.binary = cls.build('baseline', cls.part)

    @classmethod
    def build(cls, name, part):
        directory = Path(cls.tmp.name)
        cpp = directory / (name + '.cpp')
        cpp.write_text(PREAMBLE + part + DRIVER)
        binary = directory / name
        result = subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', '-Wall',
                                 '-Wextra', '-Werror', str(cpp), '-o', str(binary)],
                                capture_output=True, text=True, timeout=120)
        if os.environ.get('NS_EXC_RANGE_TEST_RECEIPTS'):
            retained = Path(os.environ['NS_EXC_RANGE_TEST_RECEIPTS']) / name
            retained.mkdir(parents=True, exist_ok=True)
            (retained/'fixture.cpp').write_bytes(cpp.read_bytes())
            (retained/'compile.log').write_text(result.stdout+result.stderr)
            (retained/'input.json').write_text(json.dumps({'cpu_sha256': hashlib.sha256(cls.source.encode()).hexdigest(), 'fixture_sha256': hashlib.sha256(cpp.read_bytes()).hexdigest(), 'compile_exit': result.returncode},indent=2)+'\n')
        if result.returncode:
            raise AssertionError(result.stderr)
        return binary

    def run_case(self, name, p, cur, ppc=0x68061000, v0213=0, budget=0, binary=None):
        binary = binary or self.binary
        args=[str(binary),f'{p:x}',f'{cur:x}',f'{ppc:x}',str(v0213),str(budget)]
        result = subprocess.run(args,capture_output=True,text=True,timeout=5)
        if os.environ.get('NS_EXC_RANGE_TEST_RECEIPTS'):
            retained=Path(os.environ['NS_EXC_RANGE_TEST_RECEIPTS'])/binary.name
            (retained/(name+'.json')).write_text(json.dumps({'argv':args,'exit':result.returncode,'stdout':result.stdout,'stderr':result.stderr},indent=2)+'\n')
        self.assertEqual(result.returncode,0,result.stderr)
        return result.stderr

    def assert_unknown(self, text, marker, p, cur):
        line=next(line for line in text.splitlines() if line.startswith(marker))
        self.assertIn(f'prev_r24_raw={p:08x} current_r24_raw={cur:08x}',line)
        self.assertIn('pc_provenance=UNKNOWN fault_origin=UNKNOWN caller=UNKNOWN',line)
        for claim in ['real faulting PC','immediate caller','entry into the dsChkErr/SysError handler','FATAL walk','origin(prev r24)']:
            self.assertNotIn(claim,text)
        return line

    def test_actual_range_and_installer_output(self):
        for name,p,cur,v in [('range',0x500001a8,0x500049ba,0),('installer',0x500001a8,0x50004912,0),('v0213',0x500001a8,0x50007ce0,1),('native-looking',0x00f10798,0x50004912,0)]:
            with self.subTest(name=name):
                text=self.run_case(name,p,cur,v0213=v)
                line=self.assert_unknown(text,'[EXC-ENTRY SYSERR]',p,cur)
                self.assertIn('observation=exception-range-edge',line)
                self.assertIn('frame_pc_bits=00411122 frame_vec_bits=0042 frame_format=UNKNOWN',line)
                self.assertIn('prevPPC=00f10798',line)
                self.assert_unknown(text,'[EXC-ENTRY #1]',p,cur)

    def test_actual_low_and_cte_output(self):
        text=self.run_case('low-native',0x00f10798,0x48,ppc=0x500e1234)
        self.assert_unknown(text,'[EXC-ENTRY #1]',0x00f10798,0x48)
        text=self.run_case('walk-window',0x00f10798,0x10)
        self.assert_unknown(text,'[EXC-ENTRY WALK-REAL]',0x00f10798,0x10)
        text=self.run_case('cte',0x500001a8,0x500bb434,v0213=1)
        self.assert_unknown(text,'[EXC-ENTRY CTE]',0x500001a8,0x500bb434)

    def test_preserved_selection_and_budget(self):
        for name,p,cur,v,b in [('inside',0x50004900,0x50004912,0,0),('same',0x50004912,0x50004912,0,0),('outside',0x500001a8,0x50003000,0,0),('other-family',0x500001a8,0x50004912,1,0),('capped',0x500001a8,0x50004912,0,8)]:
            with self.subTest(name=name):
                self.assertEqual(self.run_case(name,p,cur,v0213=v,budget=b),'')

    def test_meaningful_receipt_mutations(self):
        mutations=[('false-provenance','fault_origin=UNKNOWN','fault_origin=VERIFIED'),('mislabel-installer','observation=exception-range-edge','entry into the dsChkErr/SysError handler'),('mislabel-walk','observation=low-r24-sample','FATAL walk')]
        for name,old,new in mutations:
            with self.subTest(name=name):
                self.assertIn(old,self.part)
                binary=self.build(name,self.part.replace(old,new))
                low=name=='mislabel-walk'
                p,cur=0x00f10798,(0x10 if low else 0x50004912)
                text=self.run_case('output',p,cur,binary=binary)
                # Compilation and execution must succeed before the intended
                # receipt assertion rejects a false provenance/semantic claim.
                with self.assertRaisesRegex(AssertionError,'UNKNOWN|unexpectedly found') as rejected:
                    self.assert_unknown(text,'[EXC-ENTRY WALK-REAL]' if low else '[EXC-ENTRY SYSERR]',p,cur)
                if os.environ.get('NS_EXC_RANGE_TEST_RECEIPTS'):
                    (Path(os.environ['NS_EXC_RANGE_TEST_RECEIPTS'])/name/'assertion.log').write_text(str(rejected.exception)+'\n')


if __name__ == '__main__':
    unittest.main()
