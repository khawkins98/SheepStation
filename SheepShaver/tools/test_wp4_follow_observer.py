#!/usr/bin/env python3
"""Extract production WP4 follow code; no guest, ROM or delivery is simulated."""
import argparse
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = None


class FollowObserver(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix='wp4-follow-')
        cls.out = OUTPUT or Path(cls.temporary.name)
        cls.out.mkdir(parents=True, exist_ok=True)
        cls.serial = 0
        source = (ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text()
        main = (ROOT / 'src/Unix/main_unix.cpp').read_text()
        startup = main.split('int main(int argc, char **argv)', 1)[1]
        hook = 'wp4_ext_trial::init_follow_from_env();'
        assert startup.count(hook) == 1
        assert startup.index(hook) < startup.index('ns_wp3_init_from_env(')
        assert startup.index(hook) < startup.index('ns_run_opcode_test(')
        follow = source.split('static int follow_limit = -1;', 1)[1].split('\nvoid phase(', 1)[0]
        follow = 'static int follow_limit = -1;' + follow
        instruction = 'void instruction(' + source.split('void instruction(', 1)[1].split('\nvoid rfi(', 1)[0]
        supersede = 'void supersede(' + source.split('void supersede(', 1)[1].split('\nvoid instruction(', 1)[0]
        # Only the existing follow arm of RFI is in this fixture; the context
        # return collector is intentionally not stubbed or reinterpreted here.
        rfi = 'void rfi(' + source.split('void rfi(', 1)[1].split('\tuint32 gpr_diff = 0;', 1)[0] + '}\n'
        cls.code = r'''
#include "wp4_ext_trial.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using uint32=uint32_t;
struct TestCR { uint32 value=0x00e00000; uint32 get() const { return value; } };
struct powerpc_registers { uint32 pc=0,srr0=0,srr1=0,msr=0,lr=0,ctr=0,gpr[32]={},sprg[4]={}; TestCR cr; };
namespace wp4_ext_trial {
bool active=false;
static unsigned deliveries=7,vector_steps=3,dispatch_samples=0;
static bool stopped=false,sustained_sample=true,physical_entry=true,handler_seen=true;
static uint32 expected_handler=0;
static powerpc_registers cpu,other,*owner=&cpu;
/* FOLLOW */
/* SUPERSEDE */
/* INSTRUCTION */
/* RFI */
}
int main(int argc,char **argv) {
 using namespace wp4_ext_trial;
 assert(argc>=2);
 if(!strcmp(argv[1],"startup")) {
  /* STARTUP */
  assert(!active && follow_left==0);
  fprintf(stderr,"STARTUP-COMPLETE limit=%d\n",follow_limit);
  init_follow_from_env(); // Re-entry must not duplicate a refusal or arm.
  if(argc>2) { follow_limit_get(); follow_limit_get(); }
  return 0;
 }
 follow_limit=3; follow_left=3; active=true;
 follow_srr0=cpu.srr0=0x100; follow_srr1=cpu.srr1=0x200;
 follow_msr=cpu.msr=0x8000; follow_resume_cr=cpu.cr.get();
 const unsigned mask=unsigned(strtoul(argv[1],nullptr,0));
 cpu.srr0^=(mask&1)?4:0;cpu.srr1^=(mask&2)?4:0;
 if(mask&4)cpu.msr&=~0x8000u;
 if(mask&8)follow_msr=cpu.msr=0; // EE already clear is the retained blind spot.
 if(mask&16)cpu.msr^=0x40; // A different MSR bit must not end the follow.
 if(mask&32)instruction(&other,0x68001000,1,"native",0);
 else if(mask&64)instruction(&cpu,0x68001000,2,"native",0);
 else if(mask&128)supersede(&cpu);
 else if(mask&256)rfi(&cpu,0,0,0,0,1);
 else instruction(&cpu,0x68001000,1,"native",0);
 if(mask&32)assert(active && follow_left==3);
 else if(mask&~(8u|16u))assert(!active && follow_left==0);
 else { assert(active && follow_left==2);instruction(&cpu,0x68001004,1,"native",0);
        assert(active && follow_left==1);instruction(&cpu,0x68001008,1,"native",0);
        assert(!active && !follow_left); }
}
'''.replace('/* FOLLOW */', follow).replace('/* SUPERSEDE */', supersede).replace('/* INSTRUCTION */', instruction).replace('/* RFI */', rfi).replace('/* STARTUP */', hook)
        cls.binary = cls.compile(cls.code, 'production')

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    @classmethod
    def compile(cls, code, name):
        path = cls.out / (name + '.cpp')
        path.write_text(code)
        binary = cls.out / name
        r = subprocess.run(['c++', '-std=c++17', '-I'+str(ROOT/'src/include'), str(path), '-o', str(binary)], capture_output=True, text=True, timeout=120)
        (cls.out/(name+'-build.log')).write_text(r.stdout+r.stderr)
        assert r.returncode == 0, r.stderr
        return binary

    def run_case(self, args, value=None, binary=None):
        env = {k:v for k,v in os.environ.items() if not k.startswith('NS_')}
        if value is not None:
            env['NS_WP4_EXT_FOLLOW'] = value
        r = subprocess.run([str(binary or self.binary), *args], env=env, capture_output=True, text=True, timeout=30)
        type(self).serial += 1
        (self.out/f'case-{self.serial:03}.log').write_text(f'args={args!r} value={value!r}\n'+r.stdout+r.stderr)
        return r

    def test_startup_without_sample(self):
        for value in ('0', '-1', '65', 'bad', '1x', '999999999999999999999999999999'):
            with self.subTest(value=value):
                r = self.run_case(['startup', 'get'], value)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(r.stderr.count('follow REFUSED'), 1)
                self.assertLess(r.stderr.index('follow REFUSED'), r.stderr.index('STARTUP-COMPLETE'))
                self.assertIn('limit=0', r.stderr)
                self.assertNotIn('follow armed', r.stderr)
        for value in (None, ''):
            r = self.run_case(['startup', 'get'], value)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertNotIn('[WP4-EXT]', r.stderr)
        for value in ('1', '64', '01', '+2', ' 3'):
            r = self.run_case(['startup', 'get'], value)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertNotIn('REFUSED', r.stderr)
            self.assertEqual(r.stderr.count('follow armed='), 1)
            self.assertLess(r.stderr.index('STARTUP-COMPLETE'), r.stderr.index('follow armed='))

    def test_each_and_simultaneous_signal(self):
        for mask in range(1, 8):
            r = self.run_case([str(mask)])
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn('reason=exception-entry', r.stderr)
            for bit, name in ((1,'srr0_changed'), (2,'srr1_changed'), (4,'ee_dropped')):
                self.assertIn(f'{name}={int(bool(mask&bit))}', r.stderr)
            self.assertNotIn(' follow seq=', r.stderr)

    def test_existing_endings_and_blind_spots(self):
        for mask in (0, 8, 16):
            r = self.run_case([str(mask)])
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stderr.count(' follow seq='), 3)
            self.assertIn('reason=limit', r.stderr)
            self.assertNotIn('reason=exception-entry', r.stderr)
        for mask, reason in ((64,'nested-dispatch'), (71,'nested-dispatch'), (128,'second-ext'), (256,'rfi')):
            r = self.run_case([str(mask)])
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn('reason='+reason, r.stderr)
        r = self.run_case(['32'])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stderr, '')

    def test_startup_hook_mutant_is_caught(self):
        mutant = self.code.replace('wp4_ext_trial::init_follow_from_env();', '/* startup hook removed */')
        binary = self.compile(mutant, 'drop-startup-hook')
        r = self.run_case(['startup', 'get'], 'bad', binary)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('limit=-1', r.stderr)
        self.assertGreater(r.stderr.index('follow REFUSED'), r.stderr.index('STARTUP-COMPLETE'))


    def test_signal_mutants_are_caught(self):
        for bit, expression in ((1,'regs->srr0 != follow_srr0'), (2,'regs->srr1 != follow_srr1'), (4,'(follow_msr & 0x8000u) && !(regs->msr & 0x8000u)')):
            self.assertEqual(self.code.count(expression), 1)
            binary = self.compile(self.code.replace(expression,'false'), 'drop-signal-'+str(bit))
            r = self.run_case([str(bit)], binary=binary)
            self.assertNotEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path)
    args, remaining = parser.parse_known_args()
    OUTPUT = args.output
    unittest.main(argv=[__file__, *remaining])
