"""Actual timed RAM helper/caller slices, synthetic clock/RAM, no guest boot."""
from pathlib import Path
import hashlib
import errno
import json
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PPC = ROOT / 'src/kpx_cpu/src/cpu/ppc'


def callers(cpu):
    """Keep the actual enclosing cadence/elapsed guards and scheduled calls.

    Unrelated heartbeat work after the call is excluded. The clock, counters and
    surrounding driver are synthetic; this is not a real boot timing claim.
    """
    pieces = []
    for name, count, last, lane in (('jit_step', 'jit_block_count', 'last_t', 0),
                                    ('interp_step', 'interp_block_count', 'interp_last_t', 1)):
        start = cpu.index(f'if (({count} & 0xFFF) == 0)')
        end = cpu.index(f'ns_timed_ram_check({lane},now);', start) + len(f'ns_timed_ram_check({lane},now);')
        fragment = cpu[start:end]
        assert fragment.count('{') == 2 and fragment.count('}') == 0, 'scheduled call left expected guard ancestry'
        assert f'if (now - {last} >= 5.0)' in fragment
        pieces.append(f'void {name}(){{{fragment}\n{last}=now;\n}}}}}}')
    start = cpu.index('  do_instruction_jit:')
    end = cpu.index('ns_timed_ram_check(2,0);', start) + len('ns_timed_ram_check(2,0);')
    # Keep the actual unsupported-lane call and its position before runtime
    # admission. The rest of canonical dispatch can gain unrelated observers
    # with their own dependencies; compiling those in this tiny RAM fixture
    # would test neither the timed dump nor its clock-read contract.
    canonical = cpu[start:end]
    assert canonical.count('ns_timed_ram_check(2,0);') == 1
    # (#2210: the retired research route's `if (ns_vector_route)` rejoin that used to
    # precede this call is gone; the runtime-admission order below is what remains.)
    assert cpu.index('if (!jit_runtime_enabled())', end) > end
    pieces.append('void canonical(){' + canonical[canonical.index('ns_timed_ram_check(2,0);'):] + '}')
    execute = cpu[cpu.index('void powerpc_cpu::execute(uint32 entry)'):]
    assert execute.index('ns_timed_ram_arm();') < execute.index('s_active_cpu = this;')
    pieces.append('void arm(){' + re.search(r'\bns_timed_ram_arm\(\);', execute).group() + '}')
    return '\n'.join(pieces)


PREAMBLE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
static unsigned char ram[64];
static void *RAMBaseHost=ram;
static uint32_t RAMSize=sizeof(ram);
static int short_write, bad_close, stream_fail;
static unsigned closes;
static size_t controlled_write(const void *p,size_t size,size_t n,FILE *f){
 if(short_write){errno=ENOSPC;return fwrite(p,size,n/2,f);}return fwrite(p,size,n,f);
}
static int controlled_close(FILE *f){++closes;int rc=fclose(f);if(bad_close){errno=EIO;return EOF;}return rc;}
static int controlled_error(FILE *f){return stream_fail ? 1 : ferror(f);}
#define fwrite controlled_write
#define fclose controlled_close
#define ferror controlled_error
'''
DRIVER = r'''
#undef fwrite
#undef fclose
#undef ferror
static uint64_t jit_block_count,interp_block_count;
static double last_t,interp_last_t,clock_s;
static unsigned clock_reads;
static double jit_elapsed_s(){++clock_reads;return clock_s;}
static void ns_boot_ladder_check_periodic(double){}
// Adjacent native-wire observer is outside the timed-RAM contract.
namespace ns_nvram { static void native_wire_poll() {} }
/* CALLERS */
static void *worker(void *){jit_step();return NULL;}
int main(int argc,char **argv){
 if(argc!=2)return 2;
 for(unsigned i=0;i<sizeof(ram);++i)ram[i]=(unsigned char)(i^0xa5);
 arm();
 const char *mode=argv[1];
 short_write=!strcmp(mode,"short");bad_close=!strcmp(mode,"close");stream_fail=!strcmp(mode,"stream");
 if(!strcmp(mode,"null"))RAMBaseHost=NULL;
 if(!strcmp(mode,"canonical") || !strcmp(mode,"canonical-disabled")){clock_s=1;canonical();if(clock_reads)return 13;clock_s=40;jit_block_count=4096;jit_step();}
 else {
  clock_s=30;jit_block_count=4095;jit_step();
  if(FILE *f=fopen(getenv("NS_JIT_MEMDUMP_PATH"),"rb")){fclose(f);return 11;}
  clock_s=5;jit_block_count=interp_block_count=4096;jit_step();interp_step();
  if(FILE *f=fopen(getenv("NS_JIT_MEMDUMP_PATH"),"rb")){fclose(f);return 12;}
  clock_s=30;jit_block_count=interp_block_count=8192;
  if(!strcmp(mode,"thread")){pthread_t t;pthread_create(&t,NULL,worker,NULL);pthread_join(t,NULL);}
  else if(!strcmp(mode,"interp"))interp_step();
  else jit_step();
  // Re-entry and a later alternate lane must not overwrite/retry the attempt.
  arm();clock_s=40;jit_step();interp_step();
 }
 fprintf(stderr,"[FIXTURE] closes=%u\n",closes);
 return 0;
}
'''


class TimedRamDumpTest(unittest.TestCase):
    def execute(self, mode='jit', mutation=None, seconds='30'):
        paths = [PPC / 'timed_ram_dump.h', PPC / 'ppc-cpu.cpp', Path(__file__)]
        hashes = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}
        cpu = paths[1].read_text()
        binding = cpu.split('/* #1404 TIMED RAM BINDING BEGIN', 1)[1].split('/* #1404 TIMED RAM BINDING END */', 1)[0]
        binding = binding[binding.index('#include'):]
        caller = callers(cpu)
        header = paths[0].read_text()
        mutations = {
            'ignore_short': ('written!=requested || stream_error || closed', 'stream_error || closed'),
            'ignore_close': ('written!=requested || stream_error || closed', 'written!=requested || stream_error'),
            'ignore_stream': ('written!=requested || stream_error || closed', 'written!=requested || closed'),
            'early_due': ('if(elapsed<threshold)return;', 'if(false)return;'),
            'omit_unsupported': ('pending=false;\n            fprintf(stderr,"[TIMED-RAM] UNMEASURED lane=', 'pending=false;\n            fprintf(stderr,"[OMITTED] lane='),
        }
        if mutation in mutations:
            old, new = mutations[mutation]
            self.assertEqual(header.count(old), 1)
            header = header.replace(old, new)
        if mutation == 'eager_clock':
            caller = caller.replace('ns_timed_ram_check(2,0);', 'ns_timed_ram_check(2,jit_elapsed_s());')
        if mutation == 'omit_jit':
            caller = caller.replace('ns_timed_ram_check(0,now);', '(void)now;')
        if mutation == 'omit_interp':
            caller = caller.replace('ns_timed_ram_check(1,now);', '(void)now;')
        source = PREAMBLE + binding + DRIVER.replace('/* CALLERS */', caller)
        with tempfile.TemporaryDirectory(prefix='ns1404-') as temp:
            directory = Path(temp)
            (directory / 'timed_ram_dump.h').write_text(header)
            (directory / 'test.cpp').write_text(source)
            binary = directory / 'test'
            cmd = [os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread',
                   str(directory / 'test.cpp'), '-o', str(binary)]
            compiled = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            self.assertEqual(hashes, {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths})
            dump = directory / ('missing/dump.bin' if mode == 'open' else 'dump.bin')
            env = dict(os.environ, NS_JIT_MEMDUMP_AT=seconds, NS_JIT_MEMDUMP_PATH=str(dump))
            if mode in ('disabled', 'canonical-disabled'):
                env.pop('NS_JIT_MEMDUMP_AT')
            run = subprocess.run([str(binary), mode], env=env, capture_output=True, text=True, timeout=30)
            data = dump.read_bytes() if dump.exists() else None
            retained = os.environ.get('NS_TIMED_RAM_TEST_ARTIFACTS')
            if retained:
                dest = Path(retained) / (mutation or f'{mode}-{seconds}')
                dest.mkdir(parents=True, exist_ok=True)
                (dest / 'test.cpp').write_text(source)
                (dest / 'timed_ram_dump.h').write_text(header)
                (dest / 'compile.log').write_text(compiled.stdout + compiled.stderr)
                (dest / 'runtime.log').write_text(run.stdout + run.stderr)
                (dest / 'receipt.json').write_text(json.dumps({'inputs': hashes, 'argv': cmd,
                    'mode': mode, 'threshold': seconds, 'returncode': run.returncode,
                    'compile_returncode': compiled.returncode, 'dump_bytes': None if data is None else len(data)}, indent=2))
                if data is not None:
                    (dest / 'dump.bin').write_bytes(data)
            return run, data

    def check_case(self, mode, mutation=None, seconds='30'):
        run, data = self.execute(mode, mutation, seconds)
        self.validate(mode, run, data)

    def validate(self, mode, run, data):
        self.assertEqual(run.returncode, 0, run.stderr)
        if mode in ('jit', 'interp'):
            self.assertEqual(data, bytes(i ^ 0xa5 for i in range(64)), 'actual timed file bytes')
            self.assertIn('COMPLETE lane=legacy-' + ('jit' if mode == 'jit' else 'interpreter'), run.stderr)
            self.assertEqual(run.stderr.count('[TIMED-RAM] DUE'), 1)
            self.assertIn('written=64 requested=64', run.stderr)
            self.assertIn('elapsed=30 threshold=30', run.stderr)
            self.assertEqual(run.stderr.count('[TIMED-RAM] ARMED'), 1)
        elif mode in ('open', 'short', 'close', 'stream'):
            self.assertIn('[TIMED-RAM] FAILED', run.stderr)
            self.assertNotIn('COMPLETE', run.stderr)
            self.assertIn('closes=' + ('0' if mode == 'open' else '1'), run.stderr)
            if mode == 'open':
                self.assertIn(f'stage=open errno={errno.ENOENT}', run.stderr)
                self.assertIsNone(data)
            elif mode == 'close':
                self.assertIn(f'close_rc=-1 close_errno={errno.EIO}', run.stderr)
                self.assertEqual(len(data), 64)
            elif mode == 'stream':
                self.assertIn('stream_error=1', run.stderr)
            if mode == 'short':
                self.assertEqual(len(data), 32)
                self.assertIn('written=32 requested=64', run.stderr)
                self.assertIn(f'write_errno={errno.ENOSPC}', run.stderr)
        elif mode in ('canonical', 'thread'):
            self.assertIn('UNMEASURED', run.stderr)
            self.assertIn('unsupported-lane' if mode == 'canonical' else 'non-owner-thread', run.stderr)
            self.assertIsNone(data)
            self.assertNotIn('COMPLETE', run.stderr)
            if mode == 'canonical': self.assertNotIn('[TIMED-RAM] DUE', run.stderr)
        elif mode == 'null':
            self.assertIn('reason=unavailable-ram', run.stderr)
            self.assertIsNone(data)
        elif mode in ('disabled', 'canonical-disabled'):
            self.assertNotIn('[TIMED-RAM]', run.stderr)
            self.assertIsNone(data)
        else:
            self.assertIn('REFUSED reason=invalid-positive-seconds', run.stderr)
            self.assertIsNone(data)

    def test_actual_scheduled_success(self):
        for mode in ('jit', 'interp'):
            with self.subTest(mode=mode): self.check_case(mode)

    def test_io_and_refusals(self):
        for mode in ('open', 'short', 'close', 'stream', 'canonical', 'thread', 'null', 'disabled', 'canonical-disabled'):
            with self.subTest(mode=mode): self.check_case(mode)
        for seconds in ('0', '-1', 'nan', '30junk'):
            with self.subTest(seconds=seconds): self.check_case('invalid', seconds=seconds)

    def test_mutations(self):
        for mutation, mode, failure in (
            ('eager_clock', 'canonical-disabled', '13 != 0'),
            ('ignore_short', 'short', 'FAILED'), ('ignore_close', 'close', 'FAILED'),
            ('ignore_stream', 'stream', 'FAILED'), ('early_due', 'jit', '12 != 0'),
            ('omit_unsupported', 'canonical', 'UNMEASURED'),
            ('omit_jit', 'jit', 'COMPLETE lane=legacy-jit'),
            ('omit_interp', 'interp', 'COMPLETE lane=legacy-interpreter')):
            with self.subTest(mutation=mutation):
                run, data = self.execute(mode, mutation)
                with self.assertRaisesRegex(AssertionError, re.escape(failure)):
                    self.validate(mode, run, data)


if __name__ == '__main__':
    unittest.main()
