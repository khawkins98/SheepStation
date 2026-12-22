"""Actual trace-only producer methods/call seams, strict consumers and CLI controls.

Fetch/register/backend services are synthetic. Compiled production observation
code proves placement, units and output; this is not a guest retirement test.
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import unittest

TOOLS=Path(__file__).resolve().parents[1]
PPC=TOOLS.parent/'src/kpx_cpu/src/cpu/ppc'
sys.path.insert(0,str(TOOLS/'diagnostics'))
import decode_trace_receipt as receipt
SPEC=importlib.util.spec_from_file_location('decode_trajdiff',TOOLS/'diagnostics/ss-trajdiff.py')
TD=importlib.util.module_from_spec(SPEC);SPEC.loader.exec_module(TD)


def function(source, name):
    start=source.index('void powerpc_cpu::'+name+'(')
    begin=source.index('{',start);depth=1;end=begin+1
    # These extracted methods have balanced braces in comments/strings too.
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}');end+=1
    return source[start:end]


def extract(source):
    # #2210: the research vector route and its raw-fetch seam were retired, so
    # dtrace_vector_fetch_observation and the vector seam no longer exist; the
    # receipt's vector-fetch-success unit stays in the schema but is never emitted.
    if 'void powerpc_cpu::dtrace_vector_fetch_observation(' in source:
        raise AssertionError('retired vector-fetch producer reappeared')
    return '\n'.join(function(source,n) for n in ('dtrace_log_target','dtrace_count_anchor',
            'dtrace_exact_observation','dtrace_block_entry_check'))


class DecodeTraceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp=tempfile.TemporaryDirectory();cls.addClassCleanup(cls.tmp.cleanup)
        cls.source=(PPC/'ppc-cpu.cpp').read_text();cls.header=(PPC/'decode_trace_receipt.h').read_bytes()
        cls.template=(TOOLS/'tests/decode-trace-test.cpp').read_text()
        actual=function(cls.source,'dtrace_probe_instr')
        unit=re.search(r'if\s*\(ns_dtrace_enabled\(\)\)\s+dtrace_exact_observation\([^;]+;',actual)
        if not unit:raise AssertionError('actual decode unit seam missing')
        for call in ('dtrace_probe_instr(ipc);','dtrace_probe_instr(fetch_pc,true);'):
            if cls.source.count(call)!=1:raise AssertionError('actual call not unique: '+call)
        cls.template=cls.template.replace('// INSERT_UNIT_SEAM',unit[0]).replace('// INSERT_ISI_CALL','dtrace_probe_instr(fetch_pc,true);')
        for marker in ('// INSERT_DECODE_CALL','// INSERT_OFF_CALL','// INSERT_FIELDS_CALL'):
            cls.template=cls.template.replace(marker,'dtrace_probe_instr(ipc);')
        cls.methods=extract(cls.source)
        cls.binary=cls.build('baseline',cls.methods)

    @classmethod
    def retain(cls,name,files):
        if os.environ.get('NS_DECODE_TRACE_TEST_RECEIPTS'):
            dest=Path(os.environ['NS_DECODE_TRACE_TEST_RECEIPTS'])/name;dest.mkdir(parents=True,exist_ok=True)
            for key,value in files.items():
                (dest/key).write_bytes(value if isinstance(value,bytes) else value.encode())

    @classmethod
    def build(cls,name,methods):
        directory=Path(cls.tmp.name)/name;directory.mkdir()
        cpp=directory/'fixture.cpp';cpp.write_text(cls.template.replace('// INSERT_METHODS',methods))
        (directory/'decode_trace_receipt.h').write_bytes(cls.header)
        argv=[os.environ.get('CXX','c++'),'-std=c++11','-Wall','-Wextra','-Werror',str(cpp),'-o',str(directory/'fixture')]
        result=subprocess.run(argv,capture_output=True,text=True, timeout=120)
        cls.retain(name,{'fixture.cpp':cpp.read_bytes(),'decode_trace_receipt.h':cls.header,'compile.log':result.stdout+result.stderr,
            'inputs.json':json.dumps({'cpu_sha256':hashlib.sha256(cls.source.encode()).hexdigest(),
                'header_sha256':hashlib.sha256(cls.header).hexdigest(),'fixture_sha256':hashlib.sha256(cpp.read_bytes()).hexdigest(),'compile_argv':argv,'compile_exit':result.returncode},indent=2)})
        if result.returncode:raise AssertionError(result.stderr)
        if (PPC/'ppc-cpu.cpp').read_text()!=cls.source or (PPC/'decode_trace_receipt.h').read_bytes()!=cls.header:
            raise AssertionError('production inputs changed during compilation')
        return directory/'fixture'

    def run_fixture(self,mode,binary=None):
        binary=binary or self.binary
        run=subprocess.run([str(binary),mode],capture_output=True,text=True,timeout=5)
        self.retain(binary.parent.name,{mode+'.json':json.dumps({'argv':run.args,'exit':run.returncode,'stdout':run.stdout,'stderr':run.stderr},indent=2)})
        return run

    def test_actual_producer_units_and_bounds(self):
        for mode in ('off','jit-middle','jit-leader','decode','isi','fields','max'):
            with self.subTest(mode=mode):
                run=self.run_fixture(mode);self.assertEqual(run.returncode,0,run.stderr)
                parsed=receipt.parse(run.stdout);self.assertTrue(parsed['valid'],parsed)
                answer=receipt.observation(parsed,0x100)
                self.assertEqual(answer['status'],'OBSERVED' if mode in ('jit-leader','decode','fields') else 'UNMEASURED')
                if mode=='fields':self.assertEqual(run.stderr.count(' CR='),8)
                self.assertLess(len(run.stdout),40000)
                self.assertLess(int(re.search(r'STATE_BYTES=(\d+)',run.stderr)[1]),2048)

    def test_actual_seam_mutations(self):
        cases=[
            # The vector-seam mutants (omit-observer, postfetch-pc, refusal-as-success,
            # foreign-callback, vector-data-read, shared-cadence) went with the seam (#2210).
            ('containment-as-leader',self.methods.replace('if(p==block_start_pc||a==block_start_pc)','if(p>=block_start_pc&&p<end)'),'jit-middle','targets[NS_DT_JIT_LEADER][0][0])==0'),
        ]
        for name,methods,mode,assertion in cases:
            with self.subTest(name=name):
                self.assertNotEqual(methods,self.methods)
                binary=self.build(name,methods)
                run=self.run_fixture(mode,binary)
                self.assertEqual(run.returncode,-signal.SIGABRT,run.stderr)
                self.assertIn(assertion,run.stderr)

    def test_parser_refuses_partial_mixed_and_wrong_identity(self):
        text=self.run_fixture('decode').stdout
        lines=text.splitlines();row=next(x for x in lines if '] TARGET ' in x)
        cases=[text.rsplit('[DECODE-TRACE V2] END',1)[0],text+text,
               text.replace('V2','V3'),text.replace(row,row+'\n'+row),
               text.replace('identity=observed-pc','identity=contained-target',1),
               text.replace('address=00000100','address=00000104',1),
               text.replace('observations=1','observations=18446744073709551616',1),
               text+'[DECODE-TRACE] LIVENESS: anchors fired 1x\n']
        for bad in cases:
            with self.subTest(bad=bad[-100:]):self.assertFalse(receipt.parse(bad)['valid'])
        self.assertEqual(receipt.observation(receipt.parse(text),0x200)['status'],'UNMEASURED')
        self.assertEqual(receipt.observation(receipt.parse('[DECODE-TRACE] target 00000100(alt 00000200): 99 hits'),0x100)['status'],'UNMEASURED')

    def test_consumer_mutation_controls(self):
        root=Path(self.tmp.name)
        positive=self.run_fixture('decode').stdout
        row=next(x for x in positive.splitlines() if '] TARGET ' in x)
        duplicate=positive.replace(row,row+'\n'+row)
        # Non-qualifying unit sample: isi-fetch-attempt (the vector-fetch unit has no producer since #2210).
        cases=[('accept-isi', (TOOLS/'diagnostics/decode_trace_receipt.py').read_text().replace('QUALIFYING = UNITS[:2]','QUALIFYING = UNITS'),self.run_fixture('isi').stdout),
               ('accept-duplicate',(TOOLS/'diagnostics/decode_trace_receipt.py').read_text().replace('or key in rows or','or False or'),duplicate)]
        for name,source,text in cases:
            with self.subTest(name=name):
                directory=root/name;directory.mkdir();script=directory/'decode_trace_receipt.py';script.write_text(source)
                log=directory/'boot.log';log.write_text(text)
                args=[sys.executable,str(script),'--log',str(log),'--pc','100']
                run=subprocess.run(args,capture_output=True,text=True, timeout=120)
                self.retain(name,{'consumer.py':source,'boot.log':text,'runtime.json':json.dumps({'argv':args,'exit':run.returncode,'stdout':run.stdout,'stderr':run.stderr})})
                # A survivor would remain UNMEASURED/2. These mutants execute
                # normally and demonstrably produce the forbidden OBSERVED/0.
                self.assertEqual(run.returncode,0,run.stderr)
                self.assertEqual(json.loads(run.stdout)['status'],'OBSERVED')
                with self.assertRaisesRegex(AssertionError,'0 != 2'):
                    self.assertEqual(run.returncode,2)

    def boot(self,text):
        path=Path(self.tmp.name)/'boot.log';path.write_text(text);return TD.HeavyBoot(str(path))

    def test_trajdiff_units_and_legacy_zero(self):
        lm={'heavy':{'pc':0x100,'leader':True,'anchor':0x100}}
        for mode in ('decode','jit-leader','jit-middle','isi','off'):
            run=self.run_fixture(mode);boot=self.boot(run.stdout+run.stderr)
            verdict,detail=TD.heavy_pc_verdict(lm,[boot])
            self.assertEqual(verdict,TD.REACHED if mode in ('decode','jit-leader') else TD.UNMEASURED)
            if verdict==TD.REACHED:
                self.assertEqual(detail['observed_pc'],'0x00000100')
                self.assertIn('retirement UNMEASURED',detail['note'])
        legacy='[DECODE-TRACE] LIVENESS: anchors fired 999x\n[DECODE-TRACE] target 00000100(alt 00000200): 0 hits\nNS_JIT_NO_CHAIN=1\n'
        self.assertEqual(TD.heavy_pc_verdict(lm,[self.boot(legacy)])[0],TD.UNMEASURED)
        # Independent IJIT state must not turn a new zero into its legacy shortcut.
        boot=self.boot(self.run_fixture('off').stdout);boot.ijit_trace_pcs=[0x100];boot.ijit_hits={0x900:1};boot.ijit_first_hit_line={0x900:0}
        self.assertEqual(TD.heavy_pc_verdict(lm,[boot])[0],TD.UNMEASURED)

    def test_actual_consumer_clis(self):
        root=Path(self.tmp.name)
        manifest=root/'manifest.yaml';manifest.write_text('landmarks:\n  - name: test\n    kind: R\n    heavy: {pc: 0x500e1434, anchor: 0x500e1434, leader: true}\n    qemu: {pc: 0x500e1434}\n')
        log=root/'cli.log';log.write_text(self.run_fixture('isi').stdout.replace('00000100','500e1434'))
        for mode in ([],['--json']):
            run=subprocess.run([sys.executable,str(TOOLS/'diagnostics/ss-trajdiff.py'),'--manifest',str(manifest),'--heavy',str(log)]+mode,capture_output=True,text=True, timeout=120)
            self.retain('cli',{'manifest.yaml':manifest.read_text(),'traj.log':log.read_text(),'traj-'+str(bool(mode))+'.json':json.dumps({'exit':run.returncode,'stdout':run.stdout,'stderr':run.stderr})})
            self.assertEqual(run.returncode,2,run.stderr);self.assertIn('UNDETERMINED',run.stdout)
        # Retained-log mode never invokes the guest launcher. Convert only the
        # configured address in real producer output; no counter/units invented.
        for mode in ('isi','jit-middle','off','decode'):
            log.write_text(self.run_fixture(mode).stdout.replace('00000100','500e1434')+'program_max=8\n')
            run=subprocess.run(['bash',str(TOOLS/'core/cfm-contract-gate.sh'),'--log',str(log)],capture_output=True,text=True,timeout=5)
            self.retain('cli',{'cfm-'+mode+'.log':log.read_text(),'cfm-'+mode+'.json':json.dumps({'exit':run.returncode,'stdout':run.stdout,'stderr':run.stderr})})
            self.assertEqual(run.returncode,2,run.stderr);self.assertIn('UNMEASURED',run.stdout)
        log.write_text(log.read_text()+'[CFMREG]  L[0] node+8(body)=0x12345678 name="NameRegistry"\n')
        run=subprocess.run(['bash',str(TOOLS/'core/cfm-contract-gate.sh'),'--log',str(log)],capture_output=True,text=True,timeout=5)
        self.retain('cli',{'cfm-positive.log':log.read_text(),'cfm-positive.json':json.dumps({'exit':run.returncode,'stdout':run.stdout,'stderr':run.stderr})})
        self.assertEqual(run.returncode,0,run.stdout+run.stderr);self.assertIn('not establish retirement',run.stdout)


if __name__=='__main__':unittest.main()
