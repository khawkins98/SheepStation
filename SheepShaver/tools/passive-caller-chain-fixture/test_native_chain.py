"""Native integration is mandatory on Darwin arm64; admission controls are portable."""
import importlib.util
import copy
import json
import platform
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[2]

class NativeChainIntegration(unittest.TestCase):
    # The emitted AArch64 program needs the Darwin runtime. Only this integration
    # is unmeasured elsewhere; supported-host compiler/runtime failures still fail.
    @unittest.skipUnless(platform.system()=="Darwin" and platform.machine()=="arm64",
                         "UNMEASURED: native execution requires Darwin arm64")
    def test_native_experiment(self):
        # Missing config.h (unconfigured checkout) is a prerequisite gap, not one of the
        # supported-host compiler/runtime failures above; see test_native_fixture.py.
        if not (ROOT/'SheepShaver/src/Unix/config.h').is_file():
            self.skipTest("UNMEASURED: SheepShaver/src/Unix/config.h missing; this fixture compiles ppc-jit.cpp, which needs a configured checkout (README 'Build')")
        # Retain all compiler/source/native records, including a failing attempt.
        retained=Path(tempfile.mkdtemp(prefix='nschain-test-'))
        out=retained/'native'
        result=subprocess.run([sys.executable,str(HERE/'run_native.py'),'--output',str(out)],capture_output=True,text=True,timeout=240)
        (retained/'test.stdout').write_text(result.stdout)
        (retained/'test.stderr').write_text(result.stderr)
        (retained/'test-exit.json').write_text(json.dumps({'exit':result.returncode,'output':str(out)})+'\n')
        self.assertEqual(result.returncode,0,msg=f'Native execution refused/failed (not a passing skip); retained {retained}: {result.stderr}')
        audit=json.loads((out/'independent-native-audit.json').read_text())
        self.assertTrue(audit['old_projection_byte_equal'])
        self.assertTrue(audit['poll_refused_target'])
        self.assertEqual(len(audit['cells']),4)
        self.assertTrue(all(r['old']['verdict']=='HOST_STRUCTURE_ONLY' for r in audit['cells']))
        experiment=json.loads((out/'experiment-result.json').read_text())
        self.assertEqual(experiment['verdict'],'HOST_FALSIFICATION_CONTROL_PASS')
        self.assertEqual([r['cpp'] for r in experiment['cells']],['HOST_CHAIN_ONLY','REFUSED_TRANSFER_GAP']*2)
        self.assertEqual([r['python'] for r in experiment['cells']],['HOST_CHAIN_ONLY','REFUSED_TRANSFER_GAP']*2)
        self.assertTrue(all(r['gap_omission_mutant']=='HOST_CHAIN_ONLY' for r in experiment['cells']))
        self.assertIs(experiment['caller_ready'],False)
        commands=json.loads((out/'commands.json').read_text())
        self.assertEqual(commands[0]['name'],'measurement-admission')
        self.assertEqual(commands[0]['exit'],0)
        self.assertEqual(commands[0]['argv'][0],'/bin/bash')
        self.assertEqual(commands[0]['argv'][2],'wait')
        self.assertEqual(next(r['exit'] for r in commands if r['name']=='runtime-caller-refusal'),3)
        closure=json.loads((out/'closure-after.json').read_text())
        self.assertEqual(closure['compiled_nonce_refusal_exit'],4)
        self.assertTrue(closure['binary_equal'] and closure['source_equal'])
        sys.dont_write_bytecode=True
        spec=importlib.util.spec_from_file_location('native_runner',HERE/'run_native.py')
        runner=importlib.util.module_from_spec(spec);spec.loader.exec_module(runner)
        manifest=json.loads((out/'native-receipt.json').read_text())
        process=json.loads((out/'process-identity.json').read_text())
        rows=[json.loads(x) for x in (out/'positive1/ledger.jsonl').read_text().splitlines()]
        mutations={}
        mutations['missing-arrival']=[r for r in copy.deepcopy(rows) if not(r['kind']=='ARRIVAL' and r['pc']==runner.INNER)]
        mutations['wrong-order']=copy.deepcopy(rows)
        mutations['wrong-order'][3],mutations['wrong-order'][4]=mutations['wrong-order'][4],mutations['wrong-order'][3]
        for field,value in [('block_instance',999),('nonce','0'*32),('run','wrong'),('cell','foreign'),('pid',0),('scope',999),('ordinal',99)]:
            data=copy.deepcopy(rows);data[3][field]=value;mutations['wrong-'+field]=data
        for label,data in mutations.items():
            with self.subTest(control=label):
                with self.assertRaises(ValueError):runner.check_ledger(data,'positive1',manifest['nonce'],manifest['run'],process['pid'])
        (retained/'independent-mutation-controls.json').write_text(json.dumps({k:'REFUSED' for k in mutations})+'\n')
        source=json.loads((out/'source-receipt-before.json').read_text())
        self.assertEqual(commands[0]['argv'][1],str(runner.ROOT/runner.LEASE))
        self.assertEqual(source['measurement_admission_command_index'],0)
        self.assertEqual(source['measurement_lease_helper_sha256'],source['inputs'][str(runner.ROOT/runner.LEASE)]['sha256'])
        wrong=copy.deepcopy(source['inputs']);first=next(iter(wrong));wrong[first]['sha256']='0'*64
        with self.assertRaisesRegex(ValueError,'FATAL_HARNESS_IDENTITY source'):
            runner.verify_inputs(wrong,out/'sources',Path(source['compiler']),source['compiler_sha256'])
        with self.assertRaisesRegex(ValueError,'FATAL_HARNESS_IDENTITY compiler'):
            runner.verify_inputs(source['inputs'],out/'sources',Path(source['compiler']),'0'*64)
        with self.assertRaisesRegex(ValueError,'FATAL_HARNESS_IDENTITY binary'):
            runner.verify_binary(out/'fixture','0'*64)
        print('Native artifacts retained:',retained)

class NativePlatformAdmission(unittest.TestCase):
    def test_unsupported_runner_refuses_before_compiler(self):
        # Invoke the real CLI main in an isolated process. Tripwires at compiler
        # discovery and process launch catch accidental work before admission;
        # neither a mocked refusal nor a skipped integration proves that bound.
        retained=Path(tempfile.mkdtemp(prefix='nschain-admission-'))
        script = r'''import json, platform, runpy, shutil, subprocess, sys
from pathlib import Path
runner, output, system, machine, sentinel = sys.argv[1:]
platform.system = lambda: system
platform.machine = lambda: machine
def forbidden(*args, **kwargs):
    Path(sentinel).write_text('compiler discovery or process launch attempted\n')
    raise AssertionError('unsupported host attempted compiler work')
shutil.which = forbidden
subprocess.Popen = forbidden
sys.argv = [runner, '--output', output]
runpy.run_path(runner, run_name='__main__')
'''
        for system,machine in [('Linux','arm64'),('Darwin','x86_64')]:
            with self.subTest(system=system,machine=machine):
                label=system+'-'+machine
                out=retained/label
                sentinel=retained/(label+'.compile-attempt')
                argv=[sys.executable,'-c',script,str(HERE/'run_native.py'),str(out),system,machine,str(sentinel)]
                result=subprocess.run(argv,capture_output=True,text=True,timeout=15)
                (retained/(label+'.receipt.json')).write_text(json.dumps(dict(argv=argv,exit=result.returncode,stdout=result.stdout,stderr=result.stderr),indent=2)+'\n')
                self.assertEqual(result.returncode,3,result.stdout+result.stderr)
                self.assertEqual(json.loads((out/'REFUSAL.json').read_text()),
                                 dict(verdict='UNMEASURED',reason='Darwin arm64 native execution required'))
                self.assertTrue((out/'PREREGISTRATION.json').is_file())
                self.assertFalse(sentinel.exists(),'unsupported host attempted compiler work')
                self.assertFalse((out/'commands.json').exists())
                self.assertFalse((out/'fixture').exists())
        print('NATIVE_ADMISSION_ARTIFACTS='+str(retained),flush=True)

if __name__=='__main__':unittest.main()
